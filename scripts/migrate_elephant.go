// Brings over what Elephant (Walker's backend) has kept: the clipboard's history with its images, and
// how often each application was opened.
//
//	go run scripts/migrate_elephant.go --dry-run   # only counts
//	go run scripts/migrate_elephant.go
//
// Elephant's files are only read. What bloodwalker has already is kept and merged with, so running
// this again changes nothing. Nothing that was copied is ever printed.
package main

import (
	"bytes"
	"cmp"
	"crypto/sha256"
	"encoding/gob"
	"encoding/hex"
	"errors"
	"flag"
	"fmt"
	"image"
	"image/color"
	"image/png"
	"io"
	"io/fs"
	"math"
	"os"
	"path/filepath"
	"slices"
	"strconv"
	"strings"
	"syscall"
	"time"
	"unicode/utf8"
)

// The same limits as bloodwalker/src/clipboard.blood and blood_fff/src/frecency.blood.
const (
	maxClips      = 500
	maxClipText   = 65536
	maxClipImage  = 16 << 20
	maxHistory    = 72 << 20
	maxGob        = 256 << 20
	thumbSide     = 128
	maxImageSide  = 8192
	maxImageBytes = 64 << 20
	clipsHeader   = "# bloodwalker clipboard v1"

	maxFrecency    = 1000.0
	halfLife       = 604800.0
	forgetBelow    = 0.01
	maxIDBytes     = 512
	maxUsage       = 4 << 20
	frecencyHeader = "# bloodwalker frecency v1"
)

// clipboardItem is Elephant's record of one copy.
type clipboardItem struct {
	Content string
	Img     string
	URIList []string
	Time    time.Time
	State   string
	Pinned  bool
}

// historyData is Elephant's record of how one application was opened for one query.
type historyData struct {
	LastUsed time.Time
	Amount   int
}

type history struct {
	Provider string
	Data     map[string]map[string]*historyData
}

// clip is one line of history.tsv. image and thumb hold the files still to be written.
type clip struct {
	id      string
	isImage bool
	at      int64
	pinned  bool
	mime    string
	payload string
	image   []byte
	thumb   []byte
}

type usage struct {
	score float64
	last  int64
}

// readRegular reads a regular file of at most limit bytes, and never waits for a pipe.
func readRegular(path string, limit int64) ([]byte, error) {
	f, err := os.OpenFile(path, os.O_RDONLY|syscall.O_NONBLOCK, 0)
	if err != nil {
		return nil, err
	}
	defer f.Close()
	st, err := f.Stat()
	if err != nil {
		return nil, err
	}
	if !st.Mode().IsRegular() {
		return nil, fmt.Errorf("%s: not a regular file", path)
	}
	data, err := io.ReadAll(io.LimitReader(f, limit+1))
	if err == nil && int64(len(data)) > limit {
		err = fmt.Errorf("%s: larger than %d bytes", path, limit)
	}
	return data, err
}

// readGob decodes path into out. It answers false when there is no such file.
func readGob(path string, out any) (bool, error) {
	data, err := readRegular(path, maxGob)
	if errors.Is(err, fs.ErrNotExist) {
		return false, nil
	}
	if err != nil {
		return false, err
	}
	if err := gob.NewDecoder(bytes.NewReader(data)).Decode(out); err != nil {
		return false, fmt.Errorf("%s: %w", path, err)
	}
	return true, nil
}

// contentID is how clipboard.blood names what was copied.
func contentID(data []byte) string {
	sum := sha256.Sum256(data)
	return hex.EncodeToString(sum[:16])
}

// convertItem turns one of Elephant's items into a clip, or says why it cannot be one.
func convertItem(item clipboardItem, imageDir string) (*clip, string) {
	at := int64(0)
	if !item.Time.IsZero() {
		at = item.Time.Unix()
	}
	if item.Img != "" {
		path := item.Img
		if !filepath.IsAbs(path) {
			path = filepath.Join(imageDir, path)
		}
		data, err := readRegular(path, maxClipImage)
		if errors.Is(err, fs.ErrNotExist) {
			return nil, "image file missing"
		}
		if err != nil {
			return nil, "image unreadable or too large"
		}
		thumb, reason := makeThumb(data)
		if reason != "" {
			return nil, reason
		}
		id := contentID(data)
		return &clip{id: id, isImage: true, at: at, pinned: item.Pinned, mime: "image/png", payload: "images/" + id + ".png", image: data, thumb: thumb}, ""
	}
	text, mime := item.Content, "text/plain"
	if text == "" && len(item.URIList) > 0 {
		text, mime = strings.Join(item.URIList, "\r\n")+"\r\n", "text/uri-list"
	}
	switch {
	case strings.TrimSpace(text) == "":
		return nil, "blank"
	case len(text) > maxClipText:
		return nil, "text too long"
	case !utf8.ValidString(text) || strings.ContainsRune(text, 0):
		return nil, "not text"
	}
	return &clip{id: contentID([]byte(text)), at: at, pinned: item.Pinned, mime: mime, payload: text}, ""
}

// makeThumb draws a PNG small. One too large to draw is kept without a small picture.
func makeThumb(data []byte) ([]byte, string) {
	conf, err := png.DecodeConfig(bytes.NewReader(data))
	if err != nil {
		return nil, "not a PNG"
	}
	if conf.Width > maxImageSide || conf.Height > maxImageSide || conf.Width*conf.Height > maxImageBytes/4 {
		return nil, ""
	}
	src, err := png.Decode(bytes.NewReader(data))
	if err != nil {
		return nil, "broken PNG"
	}
	var out bytes.Buffer
	if err := png.Encode(&out, shrink(src, thumbSide)); err != nil {
		return nil, "broken PNG"
	}
	return out.Bytes(), ""
}

// shrink returns src with no side longer than side, each pixel the average of the area it covers.
func shrink(src image.Image, side int) image.Image {
	b := src.Bounds()
	long := max(b.Dx(), b.Dy())
	to := min(long, side)
	w, h := max(b.Dx()*to/long, 1), max(b.Dy()*to/long, 1)
	dst := image.NewRGBA(image.Rect(0, 0, w, h))
	for y := range h {
		y0, y1 := y*b.Dy()/h, max((y+1)*b.Dy()/h, y*b.Dy()/h+1)
		for x := range w {
			x0, x1 := x*b.Dx()/w, max((x+1)*b.Dx()/w, x*b.Dx()/w+1)
			var sum [4]uint64
			for sy := y0; sy < y1; sy++ {
				for sx := x0; sx < x1; sx++ {
					// Premultiplied, so that what cannot be seen does not tint the rest.
					r, g, bl, a := src.At(b.Min.X+sx, b.Min.Y+sy).RGBA()
					sum[0] += uint64(r)
					sum[1] += uint64(g)
					sum[2] += uint64(bl)
					sum[3] += uint64(a)
				}
			}
			n := uint64((x1-x0)*(y1-y0)) * 257
			dst.SetRGBA(x, y, color.RGBA{uint8(sum[0] / n), uint8(sum[1] / n), uint8(sum[2] / n), uint8(sum[3] / n)})
		}
	}
	return dst
}

var escaper = strings.NewReplacer("\\", "\\\\", "\t", "\\t", "\n", "\\n", "\r", "\\r")

func unescape(text string) string {
	var out strings.Builder
	for i := 0; i < len(text); i++ {
		c := text[i]
		if c == '\\' && i+1 < len(text) {
			i++
			switch c = text[i]; c {
			case 't':
				c = '\t'
			case 'n':
				c = '\n'
			case 'r':
				c = '\r'
			}
		}
		out.WriteByte(c)
	}
	return out.String()
}

// isPlainName tells whether name is one file of ours, whatever a damaged history says.
func isPlainName(name string, most int) bool {
	if name == "" || len(name) > most || name[0] == '.' {
		return false
	}
	return strings.IndexFunc(name, func(r rune) bool {
		return !(r >= '0' && r <= '9' || r >= 'a' && r <= 'z' || r >= 'A' && r <= 'Z' || r == '-' || r == '_' || r == '.')
	}) < 0
}

func parseClips(text string) []*clip {
	var out []*clip
	for line := range strings.SplitSeq(text, "\n") {
		cells := strings.Split(line, "\t")
		if strings.HasPrefix(line, "#") || len(cells) != 6 || !isPlainName(cells[0], 64) {
			continue
		}
		at, err := strconv.ParseInt(cells[2], 10, 64)
		if err != nil || (cells[1] != "text" && cells[1] != "image") || (cells[3] != "0" && cells[3] != "1") {
			continue
		}
		out = append(out, &clip{id: cells[0], isImage: cells[1] == "image", at: at, pinned: cells[3] == "1", mime: cells[4], payload: unescape(cells[5])})
	}
	return out
}

func formatClips(clips []*clip) []byte {
	var out bytes.Buffer
	fmt.Fprintln(&out, clipsHeader)
	for _, c := range clips {
		kind, pinned := "text", 0
		if c.isImage {
			kind = "image"
		}
		if c.pinned {
			pinned = 1
		}
		fmt.Fprintf(&out, "%s\t%s\t%d\t%d\t%s\t%s\n", c.id, kind, c.at, pinned, c.mime, escaper.Replace(c.payload))
	}
	return out.Bytes()
}

// mergeClips joins both, newest first. The same content is one clip, as new and as pinned as either.
// Past the limit the oldest that are not pinned go, to dropped.
func mergeClips(have, more []*clip) (kept, dropped []*clip) {
	known := map[string]*clip{}
	for _, c := range slices.Concat(have, more) {
		old := known[c.id]
		if old == nil {
			known[c.id] = c
			kept = append(kept, c)
			continue
		}
		old.at = max(old.at, c.at)
		old.pinned = old.pinned || c.pinned
		if old.image == nil {
			old.image, old.thumb = c.image, c.thumb
		}
	}
	slices.SortStableFunc(kept, func(a, b *clip) int { return cmp.Or(cmp.Compare(b.at, a.at), strings.Compare(a.id, b.id)) })
	for i := len(kept) - 1; i >= 0 && len(kept) > maxClips; i-- {
		if !kept[i].pinned {
			dropped = append(dropped, kept[i])
			kept = slices.Delete(kept, i, i+1)
		}
	}
	if len(kept) > maxClips {
		dropped = append(dropped, kept[maxClips:]...)
		kept = kept[:maxClips]
	}
	return kept, dropped
}

func decayed(u usage, to int64) float64 {
	dt := float64(max(to-u.last, 0))
	return min(u.score*math.Exp(-math.Ln2*dt/halfLife), maxFrecency)
}

func isStableID(id string) bool {
	if len(id) > maxIDBytes || strings.HasSuffix(id, ":") {
		return false
	}
	return strings.IndexFunc(id, func(r rune) bool { return r < 32 || r == 127 }) < 0
}

// foldHistory adds up, for each application, what Elephant counted for each query apart. The score
// is as of its last use, as if every use of a query had been at that query's last.
func foldHistory(h history) (apps map[string]usage, records, skipped int) {
	uses := map[string][]usage{}
	for _, byApp := range h.Data {
		for app, d := range byApp {
			records++
			id := "desktop:" + app
			if d == nil || d.Amount <= 0 || d.LastUsed.IsZero() || !strings.HasSuffix(app, ".desktop") || !isStableID(id) {
				skipped++
				continue
			}
			uses[id] = append(uses[id], usage{float64(d.Amount), d.LastUsed.Unix()})
		}
	}
	apps = map[string]usage{}
	for id, all := range uses {
		var sum usage
		for _, u := range all {
			sum.last = max(sum.last, u.last)
		}
		// Added in a fixed order: the same input gives the same bytes.
		slices.SortFunc(all, func(a, b usage) int { return cmp.Or(cmp.Compare(a.last, b.last), cmp.Compare(a.score, b.score)) })
		for _, u := range all {
			sum.score = min(sum.score+decayed(u, sum.last), maxFrecency)
		}
		apps[id] = sum
	}
	return apps, records, skipped
}

func parseUsage(text string) map[string]usage {
	out := map[string]usage{}
	for line := range strings.SplitSeq(text, "\n") {
		cells := strings.Split(line, "\t")
		if strings.HasPrefix(line, "#") || len(cells) != 3 {
			continue
		}
		score, err1 := strconv.ParseFloat(cells[1], 64)
		last, err2 := strconv.ParseInt(cells[2], 10, 64)
		if err1 != nil || err2 != nil || math.IsNaN(score) || math.IsInf(score, 0) || score < 0 {
			continue
		}
		out[cells[0]] = usage{score, last}
	}
	return out
}

// mergeUsage takes the higher score of each, both decayed to the later use. A sum would grow with
// every run of this program.
func mergeUsage(have, more map[string]usage) map[string]usage {
	out := map[string]usage{}
	for id, u := range have {
		out[id] = u
	}
	for id, u := range more {
		old, ok := out[id]
		if !ok {
			out[id] = u
			continue
		}
		last := max(old.last, u.last)
		a, b := decayed(old, last), decayed(u, last)
		if a >= b && old.last == last {
			continue
		}
		out[id] = usage{max(a, b), last}
	}
	return out
}

func formatUsage(all map[string]usage, now int64) []byte {
	ids := make([]string, 0, len(all))
	for id, u := range all {
		if decayed(u, now) >= forgetBelow {
			ids = append(ids, id)
		}
	}
	slices.Sort(ids)
	var out bytes.Buffer
	fmt.Fprintln(&out, frecencyHeader)
	for _, id := range ids {
		score := strconv.FormatFloat(all[id].score, 'f', -1, 64)
		if !strings.Contains(score, ".") {
			score += ".0"
		}
		fmt.Fprintf(&out, "%s\t%s\t%d\n", id, score, all[id].last)
	}
	return out.Bytes()
}

// writePrivate replaces path in one step, with mode 0600.
func writePrivate(path string, data []byte) error {
	f, err := os.CreateTemp(filepath.Dir(path), "."+filepath.Base(path)+".*.tmp")
	if err != nil {
		return err
	}
	_, err = f.Write(data)
	if err == nil {
		err = f.Sync()
	}
	if closed := f.Close(); err == nil {
		err = closed
	}
	if err == nil {
		err = os.Rename(f.Name(), path)
	}
	if err != nil {
		os.Remove(f.Name())
	}
	return err
}

func readOptional(path string, limit int64) (string, error) {
	data, err := readRegular(path, limit)
	if errors.Is(err, fs.ErrNotExist) {
		return "", nil
	}
	return string(data), err
}

// saveClips merges clips into the history under dir, holding the lock that bloodwalker takes too.
func saveClips(dir string, clips []*clip) (total, dropped int, err error) {
	if err := os.MkdirAll(filepath.Dir(dir), 0o755); err != nil {
		return 0, 0, err
	}
	images := filepath.Join(dir, "images")
	thumbs := filepath.Join(images, "thumbs")
	for _, d := range []string{dir, images, thumbs} {
		if err := os.Mkdir(d, 0o700); err != nil && !errors.Is(err, fs.ErrExist) {
			return 0, 0, err
		}
	}
	lock, err := os.OpenFile(filepath.Join(dir, ".lock"), os.O_CREATE|os.O_RDWR, 0o600)
	if err != nil {
		return 0, 0, err
	}
	defer lock.Close()
	if err := syscall.Flock(int(lock.Fd()), syscall.LOCK_EX); err != nil {
		return 0, 0, err
	}
	path := filepath.Join(dir, "history.tsv")
	text, err := readOptional(path, maxHistory)
	if err != nil {
		return 0, 0, err
	}
	kept, gone := mergeClips(parseClips(text), clips)
	// First the files, so that the history never names one that is not there.
	for _, c := range kept {
		if c.image == nil {
			continue
		}
		if err := writePrivate(filepath.Join(images, c.id+".png"), c.image); err != nil {
			return 0, 0, err
		}
		if c.thumb != nil {
			if err := writePrivate(filepath.Join(thumbs, c.id+".png"), c.thumb); err != nil {
				return 0, 0, err
			}
		}
	}
	return len(kept), len(gone), writePrivate(path, formatClips(kept))
}

func saveUsage(path string, apps map[string]usage, now int64) (int, error) {
	if err := os.MkdirAll(filepath.Dir(path), 0o755); err != nil {
		return 0, err
	}
	text, err := readOptional(path, maxUsage)
	if err != nil {
		return 0, err
	}
	all := mergeUsage(parseUsage(text), apps)
	return len(all), writePrivate(path, formatUsage(all, now))
}

func run(cache, data string, dryRun bool, out io.Writer) error {
	var items map[string]clipboardItem
	hasClips, err := readGob(filepath.Join(cache, "clipboard.gob"), &items)
	if err != nil {
		return err
	}
	var h history
	hasApps, err := readGob(filepath.Join(cache, "desktopapplications_history.gob"), &h)
	if err != nil {
		return err
	}
	if !hasClips && !hasApps {
		return fmt.Errorf("%s: nothing of Elephant's here", cache)
	}

	var clips []*clip
	var texts, images, pinned int
	skipped := map[string]int{}
	for _, item := range items {
		c, reason := convertItem(item, filepath.Join(cache, "clipboardimages"))
		if c == nil {
			skipped[reason]++
			continue
		}
		clips = append(clips, c)
		if c.isImage {
			images++
		} else {
			texts++
		}
		if c.pinned {
			pinned++
		}
	}
	unique, _ := mergeClips(nil, clips)
	apps, records, badApps := foldHistory(h)

	fmt.Fprintf(out, "clipboard: %d items: %d text, %d images, %d pinned, %d distinct\n", len(items), texts, images, pinned, len(unique))
	for _, reason := range slices.Sorted(func(yield func(string) bool) {
		for r := range skipped {
			if !yield(r) {
				return
			}
		}
	}) {
		fmt.Fprintf(out, "  left out, %s: %d\n", reason, skipped[reason])
	}
	fmt.Fprintf(out, "applications: %d records for %d applications, %d left out\n", records, len(apps), badApps)
	if dryRun {
		fmt.Fprintln(out, "dry run: nothing was written")
		return nil
	}

	base := filepath.Join(data, "bloodwalker")
	if hasClips {
		total, gone, err := saveClips(filepath.Join(base, "clipboard"), clips)
		if err != nil {
			return err
		}
		fmt.Fprintf(out, "wrote the clipboard's history: %d clips, %d dropped as too old\n", total, gone)
	}
	if hasApps {
		total, err := saveUsage(filepath.Join(base, "frecency.tsv"), apps, time.Now().Unix())
		if err != nil {
			return err
		}
		fmt.Fprintf(out, "wrote how often things were used: %d entries\n", total)
	}
	fmt.Fprintln(out, "a running bloodwalkerd reads both after `bloodwalker reload`")
	return nil
}

// baseDir is an XDG directory, or its default under the home directory.
func baseDir(name, fallback string) string {
	if d := os.Getenv(name); filepath.IsAbs(d) {
		return d
	}
	return filepath.Join(os.Getenv("HOME"), fallback)
}

func main() {
	dryRun := flag.Bool("dry-run", false, "only count, write nothing")
	cache := flag.String("cache", filepath.Join(baseDir("XDG_CACHE_HOME", ".cache"), "elephant"), "Elephant's `directory`")
	data := flag.String("data", baseDir("XDG_DATA_HOME", ".local/share"), "write to bloodwalker/ in this `directory`")
	flag.Parse()
	if flag.NArg() > 0 {
		flag.Usage()
		os.Exit(2)
	}
	if err := run(*cache, *data, *dryRun, os.Stdout); err != nil {
		fmt.Fprintln(os.Stderr, "migrate_elephant:", err)
		os.Exit(1)
	}
}
