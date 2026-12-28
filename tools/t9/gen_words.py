#!/usr/bin/env python3
"""Generate src/helpers/ui/T9Words.h, the predictive text word list.

Frequencies come from subtlex-word-frequencies (ISC license, American English
subtitles): https://www.npmjs.com/package/subtlex-word-frequencies
Usage: gen_words.py path/to/index.json [word count]
"""
import json
import re
import sys
from pathlib import Path

HERE = Path(__file__).parent
KEYS = {c: d for d, cs in zip("23456789", "abc def ghi jkl mno pqrs tuv wxyz".split()) for c in cs}

# The corpus splits contractions ("didn" + "t"), so rebuild their counts.
NT = {"don": "don't", "didn": "didn't", "isn": "isn't", "doesn": "doesn't", "wasn": "wasn't",
      "couldn": "couldn't", "wouldn": "wouldn't", "haven": "haven't", "hasn": "hasn't", "aren": "aren't",
      "weren": "weren't", "shouldn": "shouldn't", "hadn": "hadn't", "ain": "ain't"}
# Estimated share of each split-off ending that belongs to each word.
ENDINGS = {
    "m": {"I'm": 1},
    "s": {"it's": .24, "that's": .2, "he's": .11, "what's": .09, "let's": .08, "there's": .06, "she's": .06,
          "here's": .03, "who's": .02, "where's": .02, "how's": .01},
    "re": {"you're": .55, "we're": .23, "they're": .17},
    "ll": {"I'll": .5, "we'll": .15, "you'll": .15, "he'll": .06, "it'll": .04, "she'll": .03, "they'll": .04},
    "ve": {"I've": .55, "you've": .2, "we've": .15, "they've": .05},
    "d": {"I'd": .5, "you'd": .15, "he'd": .1, "we'd": .08, "they'd": .05, "she'd": .05},
}
FRAGMENTS = set("t s m re ll ve d n o la de em th st ld lt lf lv il ya da ta tha wha sn ed al an' le el ls ho com "
                "sec bout hon mon thee thou thy til mr mrs dr ms sr jr mm hm il un du les des von und der ich mi "
                "hiya herr oui senor sookie frasier rory weli teli synchro subtitles ln cos bo ow aw er ah uh um "
                "nah aah ooh shh".split()) - {"nah", "uh", "um"}
# Never suggested; they can still be typed letter by letter.
BLOCKED = re.compile(r"fuck|shit|cunt|nigg|cock(s|suck)|^cock$|bitch|whore|slut|fag|asshole|^ass$|^asses$|bastard|"
                     r"^dick|^tit(s|ties)?$|pussy|^piss|^damn|goddam|^crap|wank|^twat|penis|vagina|^porn|^rap(e|ed|ist)$|"
                     r"retard|^spic|kike|chink|dyke|^homo|^nazi|^hitler|^jews?$|^sex|^horny|^nud|^boob|^hooker|"
                     r"^prostitut|^motherf|^bugger|^bollock|^arse")
TWO_LETTER = set("ah am an as at be by do go ha he hi if in is it me my no of oh ok on or so to tv uh um up us we".split())
# Cut film vocabulary down to what people write in short messages.
FILM = {"sir": .2, "captain": .2, "lord": .2, "majesty": .02, "lieutenant": .1, "colonel": .1, "sergeant": .2,
        "detective": .2, "madam": .1, "kill": .3, "killed": .4, "murder": .1, "gun": .4, "prince": .2, "princess": .2,
        "king": .5, "god": .5, "hell": .3, "devil": .2, "agent": .3, "general": .5, "gonna": .3, "gotta": .3,
        "wanna": .3, "bye": 2, "thanks": 3, "ok": 4, "okay": .5, "hi": 2, "tomorrow": 2, "tonight": 1.5, "today": 1.5}


def words_in(path):
    return [line for line in path.read_text().splitlines() if line and not line.startswith("#")]


def build(corpus, size):
    raw = {e["word"].lower(): e["count"] for e in corpus}
    counts = {}
    for word, count in raw.items():
        if not re.fullmatch(r"[a-z]{2,15}", word) or word in NT or word in FRAGMENTS or BLOCKED.search(word):
            continue
        if len(word) == 2 and word not in TWO_LETTER:
            continue
        counts[word] = count * FILM.get(word, 1)
    counts["a"], counts["I"] = raw["a"], raw["i"]
    for stem, word in NT.items():
        counts[word] = raw.get(stem, 0)
    cant = raw["t"] - sum(raw.get(stem, 0) for stem in NT)  # what is left is can't and won't
    counts["can't"], counts["won't"] = cant * .7, cant * .3
    counts["won"] = max(raw["won"] - counts["won't"], 3000)
    for ending, shares in ENDINGS.items():
        for word, share in shares.items():
            counts[word] = raw.get(ending, 180000) * share  # "ve" is missing from the corpus

    floor = 0
    for line in words_in(HERE / "domain_words.txt"):
        if line[0] == "@":
            floor = int(line[1:])
            continue
        for word in line.split():
            counts[word] = max(counts.get(word, 0), floor)
    for word in " ".join(words_in(HERE / "names.txt")).split():
        shown = "TV" if word == "tv" else word.capitalize()
        count = counts.pop(word, 0)
        counts[shown] = max(count * .1, 300)  # films use names far more than messages do

    ranked = sorted(counts, key=lambda w: (-counts[w], w))
    return ranked[:size]


def load_pairs():
    pairs = {}
    for line in words_in(HERE / "pairs.txt"):
        before, after = line.split(":")
        pairs.setdefault(before, []).extend(w for w in after.split() if w not in pairs.get(before, []))
    return pairs


def digits(word):
    return "".join(KEYS[c] for c in word.lower() if c in KEYS)


def main():
    corpus = json.loads(Path(sys.argv[1]).read_text())
    words = build(corpus, int(sys.argv[2]) if len(sys.argv) > 2 else 8000)
    groups = [[w for w in words if digits(w)[0] == key] for key in "23456789"]
    out = ["#pragma once", "",
           "// Generated by tools/t9/gen_words.py, do not edit. Frequencies: subtlex-word-frequencies,",
           "// Copyright (c) 2015 Zeke Sikelianos, ISC license (tools/t9/LICENSE.subtlex).",
           f"// {len(words)} words grouped by first key (2-9), most frequent first, separated by spaces.",
           "static const char* const T9_WORDS[8] = {"]
    for group in groups:
        line = ""
        for word in group:
            if len(line) + len(word) > 108:
                out.append(f'  "{line}"')
                line = ""
            line += word + " "
        out += [f'  "{line}",', ""]
    out[-1] = "};"
    out += ["", "// Words to prefer after another one. '.' is the start of a sentence.",
            "static const char T9_PAIRS[] ="]
    out += [f'  "|{before.lower()}: {" ".join(after)} "' for before, after in load_pairs().items()]
    out[-1] += ";"
    (HERE / "../../src/helpers/ui/T9Words.h").resolve().write_text("\n".join(out) + "\n")


if __name__ == "__main__":
    main()
