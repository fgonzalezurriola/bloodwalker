package main

import (
	"bytes"
	"encoding/gob"
	"image"
	"image/png"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"
)

func writeGob(t *testing.T, path string, v any) {
	t.Helper()
	var out bytes.Buffer
	if err := gob.NewEncoder(&out).Encode(v); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(path, out.Bytes(), 0o600); err != nil {
		t.Fatal(err)
	}
}

func fakeCache(t *testing.T) string {
	dir := t.TempDir()
	if err := os.Mkdir(filepath.Join(dir, "clipboardimages"), 0o700); err != nil {
		t.Fatal(err)
	}
	var pic bytes.Buffer
	if err := png.Encode(&pic, image.NewRGBA(image.Rect(0, 0, 300, 100))); err != nil {
		t.Fatal(err)
	}
	shot := filepath.Join(dir, "clipboardimages", "a.png")
	if err := os.WriteFile(shot, pic.Bytes(), 0o600); err != nil {
		t.Fatal(err)
	}
	at := time.Unix(1_700_000_000, 0)
	writeGob(t, filepath.Join(dir, "clipboard.gob"), map[string]clipboardItem{
		"a": {Content: "one\ttwo\nback\\slash", Time: at, Pinned: true},
		"b": {Img: shot, Time: at.Add(time.Minute)},
		"c": {Img: shot + ".gone", Time: at},
		"d": {Content: "  \n", Time: at},
		"e": {Content: strings.Repeat("x", maxClipText+1), Time: at},
		"f": {URIList: []string{"file:///a", "file:///b"}, Time: at.Add(time.Hour)},
	})
	now := time.Now()
	writeGob(t, filepath.Join(dir, "desktopapplications_history.gob"), history{Provider: "desktopapplications", Data: map[string]map[string]*historyData{
		"fi": {"firefox.desktop": {LastUsed: now, Amount: 2}},
		"":   {"firefox.desktop": {LastUsed: now.Add(-7 * 24 * time.Hour), Amount: 4}, "bad\tname.desktop": {LastUsed: now, Amount: 1}},
	}})
	return dir
}

func migrate(t *testing.T, cache, data string, dryRun bool) string {
	t.Helper()
	var out bytes.Buffer
	if err := run(cache, data, dryRun, &out); err != nil {
		t.Fatal(err)
	}
	return out.String()
}

func TestDryRunCountsAndWritesNothing(t *testing.T) {
	cache, data := fakeCache(t), t.TempDir()
	out := migrate(t, cache, data, true)
	for _, want := range []string{"6 items: 2 text, 1 images, 1 pinned, 3 distinct", "blank: 1", "image file missing: 1", "text too long: 1", "3 records for 1 applications, 1 left out"} {
		if !strings.Contains(out, want) {
			t.Errorf("no %q in:\n%s", want, out)
		}
	}
	if left, _ := os.ReadDir(data); len(left) != 0 {
		t.Errorf("wrote %v", left)
	}
}

func TestMigratingTwiceIsMigratingOnce(t *testing.T) {
	cache, data := fakeCache(t), t.TempDir()
	dir := filepath.Join(data, "bloodwalker", "clipboard")
	migrate(t, cache, data, false)
	first, err := os.ReadFile(filepath.Join(dir, "history.tsv"))
	if err != nil {
		t.Fatal(err)
	}
	used, _ := os.ReadFile(filepath.Join(data, "bloodwalker", "frecency.tsv"))
	migrate(t, cache, data, false)
	second, _ := os.ReadFile(filepath.Join(dir, "history.tsv"))
	usedAgain, _ := os.ReadFile(filepath.Join(data, "bloodwalker", "frecency.tsv"))
	if !bytes.Equal(first, second) || !bytes.Equal(used, usedAgain) {
		t.Error("the second run changed something")
	}

	clips := parseClips(string(first))
	if len(clips) != 3 || clips[0].mime != "text/uri-list" || !clips[1].isImage || clips[2].payload != "one\ttwo\nback\\slash" || !clips[2].pinned {
		t.Fatalf("read back wrong: %d clips", len(clips))
	}
	small, err := os.Open(filepath.Join(dir, "images", "thumbs", clips[1].id+".png"))
	if err != nil {
		t.Fatal(err)
	}
	defer small.Close()
	if c, err := png.DecodeConfig(small); err != nil || c.Width != 128 || c.Height != 42 {
		t.Errorf("small picture: %v %v", c, err)
	}
	for path, want := range map[string]os.FileMode{dir: 0o700, filepath.Join(dir, "images"): 0o700, filepath.Join(dir, "history.tsv"): 0o600, filepath.Join(dir, clips[1].payload): 0o600} {
		if st, err := os.Stat(path); err != nil || st.Mode().Perm() != want {
			t.Errorf("%s: %v %v", path, st.Mode(), err)
		}
	}
	// Two now, and four of a half-life ago.
	u := parseUsage(string(used))["desktop:firefox.desktop"]
	if u.score < 3.999 || u.score > 4.001 {
		t.Errorf("score %v", u.score)
	}
}

func TestMergeKeepsPinnedAndNewest(t *testing.T) {
	var many []*clip
	for i := range maxClips + 10 {
		many = append(many, &clip{id: string(rune('a'+i%26)) + strings.Repeat("x", i/26), at: int64(i), pinned: i == 0})
	}
	kept, dropped := mergeClips([]*clip{{id: "a", at: 5}}, many)
	if len(kept) != maxClips || len(dropped) != 10 || kept[0].at != maxClips+9 {
		t.Fatal(len(kept), len(dropped))
	}
	last := kept[len(kept)-1]
	if last.id != "a" || !last.pinned || last.at != 5 {
		t.Errorf("the pinned one went, or lost its later time: %+v", last)
	}
}
