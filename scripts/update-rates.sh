#!/usr/bin/env bash
# Fetches the day's euro exchange rates into bloodwalker's rates.tsv. bloodwalker itself never goes
# online: this script does, by hand or from examples/bloodwalker-rates.timer. Needs curl and python3.
set -euo pipefail

data_home="${XDG_DATA_HOME:-}"
# As bloodwalker does, ignore a relative XDG_DATA_HOME.
if [[ "$data_home" != /* ]]; then
    data_home="${HOME:?HOME is not set}/.local/share"
fi
target="$data_home/bloodwalker/rates.tsv"

work="$(mktemp -d)"
trap 'rm -rf -- "$work"' EXIT

# fetch SOURCE URL: writes the rates to $target, or fails and leaves it as it was.
fetch() {
    curl -fsSL --max-time 10 --max-filesize 1048576 --proto '=https' --proto-redir '=https' -o "$work/$1.json" -- "$2" || return 1
    python3 -I - "$1" "$work/$1.json" "$target" <<'PY'
import datetime
import json
import math
import os
import re
import sys
import tempfile

# What bloodwalker converts between. These go first, since it reads only so many lines.
KNOWN = (
    "EUR USD CZK CLP GBP PLN HUF CHF SEK NOK DKK CAD AUD NZD JPY CNY HKD SGD KRW INR THB MXN BRL ARS "
    "COP PEN UYU TRY RON BGN ISK ZAR ILS AED SAR"
).split()
MAX_RATES = 300
MAX_BYTES = 32768


def read_rates(source, path):
    """The day and the rates by code, whichever of the two services they came from."""
    with open(path, encoding="utf-8") as f:
        data = json.load(f)
    if source == "fawazahmed0":
        day = datetime.date.fromisoformat(data["date"])
        raw = {code.upper(): rate for code, rate in data["eur"].items()}
    else:
        if data["result"] != "success" or data["base_code"] != "EUR":
            raise ValueError("not a list of euro rates")
        day = datetime.datetime.fromtimestamp(data["time_last_update_unix"], datetime.timezone.utc).date()
        raw = data["rates"]
    rates = {}
    for code, value in raw.items():
        if not re.fullmatch(r"[A-Z]{3}", code) or isinstance(value, bool) or not isinstance(value, (int, float)):
            continue
        value = float(value)
        if math.isfinite(value) and 0 < value < 1e12:
            rates[code] = value
    if abs(rates.get("EUR", 1.0) - 1.0) > 1e-9:
        raise ValueError("the euro is not worth a euro")
    rates["EUR"] = 1.0
    if sum(code in rates for code in KNOWN) < len(KNOWN) // 2 or not {"USD", "CZK", "CLP"} <= rates.keys():
        raise ValueError("too few rates")
    return day, rates


def write_atomically(target, text):
    folder = os.path.dirname(target)
    os.makedirs(folder, mode=0o700, exist_ok=True)
    fd, temp = tempfile.mkstemp(prefix=".rates.", suffix=".tmp", dir=folder)
    try:
        with os.fdopen(fd, "w", encoding="ascii", newline="\n") as f:
            f.write(text)
            f.flush()
            os.fchmod(f.fileno(), 0o600)
            os.fsync(f.fileno())
        os.replace(temp, target)
    except BaseException:
        os.unlink(temp)
        raise
    folder_fd = os.open(folder, os.O_RDONLY | os.O_DIRECTORY)
    try:
        os.fsync(folder_fd)
    finally:
        os.close(folder_fd)


def main():
    source, path, target = sys.argv[1:]
    day, rates = read_rates(source, path)
    codes = [c for c in KNOWN if c in rates] + sorted(rates.keys() - set(KNOWN))
    lines = ["# bloodwalker rates v1", f"# date={day.isoformat()}", f"# source={source}", "# base=EUR"]
    lines += [f"{code}\t{rates[code]!r}" for code in codes[:MAX_RATES]]
    text = "\n".join(lines) + "\n"
    if len(text) > MAX_BYTES:
        raise ValueError("too much to write")
    write_atomically(target, text)
    print(f"{target}: {min(len(codes), MAX_RATES)} rates of {day.isoformat()} from {source}")


try:
    main()
except (ArithmeticError, AttributeError, KeyError, OSError, TypeError, ValueError) as e:
    sys.exit(f"update-rates: {sys.argv[1]}: {type(e).__name__}: {e}")
PY
}

fetch fawazahmed0 "https://cdn.jsdelivr.net/npm/@fawazahmed0/currency-api@latest/v1/currencies/eur.json" ||
    fetch open.er-api.com "https://open.er-api.com/v6/latest/EUR" || {
    echo "update-rates: no source answered; $target is as it was" >&2
    exit 1
}

# A daemon that runs also sees the file change by itself. `reload` never starts one.
if command -v bloodwalker >/dev/null 2>&1; then
    bloodwalker reload >/dev/null 2>&1 || true
fi
