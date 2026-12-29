# What the Fugue?!

**[Source ZIP](https://github.com/CyberspaceVii/wtf/releases/latest/download/wtf.zip) · [Source tar.gz](https://github.com/CyberspaceVii/wtf/releases/latest/download/wtf.tar.gz) · [All releases](https://github.com/CyberspaceVii/wtf/releases)**

Give `wtf` a number and it writes a piece of music to a stereo WAV file.
Give it the same number again and you can hear what happens when you swap
the synth lead for a flute or let three voices chase each other around.

<p align="center">
  <img src="wtf.svg" alt="What the Fugue?!" width="340">
</p>

## Build and run

Unpack the ZIP or tar.gz and open a terminal in the folder containing
`Makefile`. You’ll need Make and a C99 compiler such as GCC or Clang.
On Debian or Ubuntu, `sudo apt install build-essential` supplies both.

```sh
make
./wtf -d 30 -o first.wav
```

Open `first.wav` in your music player. The instruments, reverb and echo are
all synthesized locally. The file is 16-bit stereo PCM at 44.1 kHz, about
10 MiB per minute.

If you have a compiler handy, you can also build it in one command.

```sh
cc -std=c99 -O2 wtf.c -lm -o wtf
```

Running `./wtf` on its own gives you 90 seconds at 88 BPM using seed 42.
It writes to `out.wav` in the current directory. Pick a different filename
with `-o` to keep a take you like. Existing files get overwritten.

## Where’s the fugue?

Turn on `--fugue` and give it a little time. The program picks out a
phrase that keeps coming back. Once it finds one, another voice picks it
up, moves it to a different pitch and starts playing with the timing.

```sh
./wtf --fugue --fugue-voices 2 -d 90 -o duet.wav
./wtf --fugue --fugue-voices 3 --stretto 0.8 -d 90 -o trio.wav
```

Listen for the next voice coming in before the last one finishes. That
overlap is called stretto. Turn up `--stretto` to hear it more often.
Raise `--subject-memory` to keep a phrase around longer or
`--subject-mutation` to give it more room to change.

## Change the instruments

Try these with the same seed. The first uses the built-in synths. The
second adds plucked and struck strings, kalimba and sympathetic resonance.
The third puts a flute out front.

```sh
./wtf -s 17 -d 45 -o synth.wav
./wtf -s 17 -d 45 --ensemble resonant -o strings.wav
./wtf -s 17 -d 45 --woodwind 1 --woodwind-type flute --guitar 0.35 -o flute.wav
```

You can mix the instruments individually. For a quieter lead and a little
more harp, try `--ensemble resonant --lead-mix 0.1 --harp 0.7`.
Run `./wtf --help` for the full list.

## Find a different piece

Change `-s` first. If you like what you hear, keep the seed and adjust one
setting at a time.

| Option | Default | What it changes |
| --- | --- | --- |
| `-d` | 90 | Length in seconds |
| `-t` | 88 | Tempo in beats per minute, from 45 to 160 |
| `-e` | 0.62 | How busy the piece gets, from 0.1 to 1 |
| `-c` | 0.35 | How far the harmony wanders, from 0 to 1 |
| `-r` | 0.45 | How freely the rhythms move against each other, from 0 to 1 |

### Let a file start it off

What does this README sound like?

```sh
./wtf --seed-file README.md -o readme.wav
./wtf --input README.md -o layout.wav
```

`--seed-file` takes any file and turns its contents into a number. You can
rename the file and get the same result. Save the decimal seed it prints
and use it later with `-s`.

`--input` looks at the layout of text. Line breaks, blank space and clusters
of characters influence the opening chord, rhythm and energy. Try moving
a paragraph or indenting a few lines. Use `--input-strength` to vary the
effect from 0 to 1. The default is 0.65.

Both options can read the same file in one pass, even from a pipe.

```sh
cat README.md | ./wtf --seed-file - --input - --fugue -o both.wav
```

## License

[WTFPL](LICENSE). By cyberspace7.

[cyberspace7.org](https://cyberspace7.org)
