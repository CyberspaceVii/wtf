# What the Fugue?!

**[Source ZIP](https://github.com/CyberspaceVii/wtf/releases/latest/download/wtf.zip) · [Source tar.gz](https://github.com/CyberspaceVii/wtf/releases/latest/download/wtf.tar.gz) · [All releases](https://github.com/CyberspaceVii/wtf/releases)**

How long can you keep playing the same thing before it turns into
something else?

What the Fugue?! is a little C program that makes music and writes it to a
stereo WAV file. A chord keeps coming home, a phrase gets stuck in its head,
and eventually another voice steals it. That last part is where the fugue
comes in.

<p align="center">
  <img src="wtf.svg" alt="What the Fugue?!" width="340">
</p>

## Have a listen

These MP3s were made with the [v1.0.0 source](https://github.com/CyberspaceVii/wtf/releases/tag/v1.0.0).

Start with **[Alien Noodle Shop](https://github.com/CyberspaceVii/wtf/releases/download/v1.0.0/noodle_shop_76bpm.mp3)** (1:00).
Somewhere on the other side of the galaxy, it’s three in the morning,
the broth is still hot and this is playing over the counter.

**[Three Voices](https://github.com/CyberspaceVii/wtf/releases/download/v1.0.0/three_voices.mp3)** (1:30) takes a few seconds to
get going. Listen for the answer around 0:06 and the next voice coming
in just before 0:10. At 0:05 the program had already picked out a five-note
phrase from its own playing. That’s the tune they’re passing around.

**[Grid](https://github.com/CyberspaceVii/wtf/releases/download/v1.0.0/grid.mp3)** and **[One Space Over](https://github.com/CyberspaceVii/wtf/releases/download/v1.0.0/shifted.mp3)**
(0:45 each) start with the same seed, instruments and opening chord.
The second drawing has one extra space on the middle line.
[Try it yourself](#one-space-over).

## How a tune gets stuck

There’s a tug of war between two kinds of memory. The more often a note
turns up, the more pull it has on the next chord. Chords that share notes
with the last chord have a head start, too. Left to itself, that’s a good
way to spend the evening going round in circles.

So the program also gets tired of things. Each time it uses a chord root,
that root gets a little less attractive. It takes about 14 seconds for that fatigue
to fall to a third of its strength. The key takes over a minute to fade
by the same amount. By the time a chord comes back around, it can
sound like home again.

The same trick works on a smaller scale. A little figure starts repeating,
then one note slips. That change becomes part of what the next pass remembers.
Five coupled clocks keep time for the chords, bass, motif, lead and shimmer.
They tug each other into step and drift apart again. Even a small change
in timing can put a familiar phrase over a different chord.

That’s the experiment behind `wtf`. How much can you disturb a repeating
pattern and still recognize it? Try keeping the seed fixed and nudging
`-c` up a little at a time. Then try it with `-r` and listen to the rhythm.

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

### Alien Noodle Shop

Here’s the full recipe. The quiet lead leaves room for the harp, sitar,
dulcimer and kalimba to ring out between the beats.

```sh
mkdir -p demos_resonant
./wtf -s 888 -d 60 -t 76 -e 0.44 -c 0.14 -r 0.22 \
      --ensemble resonant \
      --lead-mix 0.10 --harp 0.72 --sitar 0.58 --dulcimer 0.46 \
      --kalimba 0.38 --guitar 0.22 --sympathetic 0.55 --physical-percussion 0.35 \
      -o demos_resonant/noodle_shop_76bpm.wav
```

## Where’s the fugue?

Turn on `--fugue` and give it a little time. The program picks out a
phrase that keeps coming back. Once it finds one, another voice picks it
up, moves it to a different pitch and starts playing with the timing.

```sh
./wtf --fugue --fugue-voices 2 -d 90 -o duet.wav
./wtf -s 42 -d 90 --fugue --fugue-voices 3 --stretto 0.8 -o three_voices.wav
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

## One space over

The idea for `--input` came from [Yusuke Endoh’s ASCII fluid simulator](https://www.ioccc.org/2012/endoh1/index.html).
Endoh lets you draw a world. A row of `#` characters holds the water back.
Leave a gap and the water drains through.

What the Fugue?! borrows that idea and uses the balance of ink and empty
space on the page to set five musical clocks running.

`wtf` folds the page onto a grid 12 rows high and 16 columns wide. The rows
give some pitches a head start. The columns set the five clocks slightly
out of step. A `#` carries two and a half times the weight of an ordinary
letter. Once the music starts, the program leaves the page behind.

Here are the two drawings from the recordings. Watch the second `#` on
the middle line.

```sh
printf '#   #   #   #\n    #   #\n#   #   #   #\n' | ./wtf -s 17 -d 45 --input - --ensemble resonant -o grid.wav
printf '#   #   #   #\n    #    #\n#   #   #   #\n' | ./wtf -s 17 -d 45 --input - --ensemble resonant -o shifted.wav
```

Both takes open in D minor. In the first, the same few chords keep turning
up. Move that one mark to the right and the harmony takes a different route.
Set `--input-strength` to 0 on both runs and you’ll get the same audio.
The default is 0.65.

### Using a whole file

What does this README sound like?

```sh
./wtf --seed-file README.md -o readme.wav
./wtf --input README.md -o layout.wav
```

`--seed-file` takes any file and turns its contents into a number. You can
rename the file and get the same result. Save the decimal seed it prints
and use it later with `-s`.

With `--input`, try keeping the words and changing the indentation.
With `--seed-file`, even one extra space gives you a fresh seed.

Both options can read the same file in one pass, even from a pipe.

```sh
cat README.md | ./wtf --seed-file - --input - --fugue -o both.wav
```

## License

[WTFPL](LICENSE). By cyberspace7.

[cyberspace7.org](https://cyberspace7.org)
