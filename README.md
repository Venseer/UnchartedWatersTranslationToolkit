# Uncharted Waters 1 & 2 translation toolkit

Translate the Steam versions of *Daikoukai Jidai* (`uw1`) and *Daikoukai Jidai II* (`uw2`).

Both are the original PC-98 games running in a built-in emulator. A small `ddraw.dll`
beside the game's EXE changes the text on the emulated floppy disks in memory when the
game starts. It also translates the window around the game and makes it resizable. No game
file is modified, and the game still starts from Steam as usual.

## The game window

Drag the window's edges to any size, or maximize it; the picture grows with it. The first
menu, "Screen", offers:

| Menu item | What it does |
|---|---|
| Size x1 to x6 | sets the window to that multiple of the original 640 x 400 picture. Sizes too big for your screen are greyed out |
| Full screen | also Alt+Enter. Move the pointer to the top edge to get the menu bar |
| Square pixels (8:5) | the picture as the game stores it |
| Old monitor (4:3) | slightly taller, as on a monitor of the time |
| Stretch to the window | fills the window, whatever its shape |
| Whole multiples only | enlarges only by 1, 2, 3..., so every pixel has the same size |
| Smooth edges | evens out uneven pixels at in-between sizes |

The choices are remembered in `uwtl.ini` beside the EXE. Delete it to go back to the defaults.

## Controller

Any controller that shows up as an Xbox (XInput) pad works, and can be plugged in while the
game runs. "Use a controller" in the "Screen" menu turns it on and off;
the choice is remembered (`on=1` or `on=0` under `[controller]` in `uwtl.ini`).

| Control | What it does |
|---|---|
| D-pad, left stick | directions |
| Right stick | moves the mouse pointer |
| A | confirm: Enter, or a click if you moved the pointer last |
| B | cancel: Esc, or a right click if you moved the pointer last |
| X, right trigger, right stick press | click |
| Left trigger | right click |
| Y / right shoulder | the keys Y / N, for "(Y/N)?" questions |
| Hold left shoulder | enter a number: up and down change the digit, right goes to the next one, left deletes |
| Start, Back | open the menu bar, for example to change disks; D-pad and A to choose, B to close |

- **Uncharted Waters 1:** answer "No" to "Use the mouse?" to play with the D-pad. With "Yes" the
  game listens only to the pointer.
- **Uncharted Waters 2:** the left stick also gives diagonals, which are ignored in town. Set
  `diagonals=0` to turn them off.

To change a button, edit the `[controller]` section of `uwtl.ini` while the game is closed.
Possible values: `confirm`, `cancel`, `click`, `rightclick`, `menu`, `number`, `enter`, `esc`,
`space`, `tab`, `backspace`, `up`, `down`, `left`, `right`, a letter, a digit, `f1` to `f9`, or
`none`. `pointer_speed` is in percent.

**Steam:** Steam lists these games as having no controller support, so it may use a layout that
imitates keyboard and mouse and hides the controller from the game. To let the game see it, do
one of these for each game:

- Open the controller layout from the game's page in the library and choose the template
  "Gamepad". Steam Input stays on, so its remapping works too.
- Or, in Properties > Controller, choose "Disable Steam Input".

`uwtl.log` contains "controller 0 found" when the game sees it.

## Getting started

This repository holds no text or data of the games. Everything Japanese is read from your own
copy, once per game. Python 3.11 or newer is needed, with no extra packages; on Windows, type
`py` instead of `python3`. `uw1` is the first game, `uw2` the second.

You also need `ddraw.dll` in `toolkit/proxy/build`: take it from a release, or build it with
`sh proxy/build.sh` (needs clang, lld and Wine's development files).

From the `toolkit` folder:

```sh
python3 -m uwtl dump uw1 "<game folder>"      # then start the game once from Steam and quit
python3 -m uwtl collect uw1 "<game folder>"   # puts the game's disks and EXE into work/uw1
python3 -m uwtl extract uw1                   # makes originals/uw1 and translations/uw1
python3 -m uwtl build uw1
python3 -m uwtl install uw1 "<game folder>"
```

If `work/uw1` already has the disks but not the EXE, use `extract uw1 "<game folder>"` once.

| Folder | What it is | In Git |
|---|---|---|
| `toolkit/languages/en` | the English translation, without the Japanese | yes |
| `toolkit/translations` | where you work: Japanese and translation side by side | no |
| `toolkit/originals` | the untranslated text, read-only, to look things up | no |
| `work` | the game's disks and EXE, and the finished `translation.dat` | no |

## Translating

1. Open a file in `translations/uw1` or `translations/uw2` (CSV, UTF-8) in a spreadsheet
   program. Import every column as **text**, or ids like `001260` get damaged.
2. Fill in the `translation` column. Leave it empty to keep the Japanese. `notes` is yours;
   do not touch the other columns.
3. `build` and `install` as above, and look at it in the game. `check` reports mistakes
   without writing anything; `uninstall` removes every added file from the game.
4. `python3 -m uwtl save uw1` writes your work to `languages/en/uw1`. **Commit that folder.**

After pulling someone else's changes, run `extract` again. It adds the new lines and never
replaces yours; it tells you if some differ. `extract uw1 --reload` takes the saved ones instead.

**Another language:** `save`, move the `translations` folder away, then
`python3 -m uwtl extract uw1 --language pt`. From then on, `save` writes to `languages/pt`.

In `languages`, `check` is a fingerprint of the Japanese line. It stops a translation from
ending up on the wrong line, so do not change it.

### What the text contains

| In the text | Meaning |
|---|---|
| `\n` | line break |
| `{C2}` `{B0}` | text colour, background colour |
| `{W}` | short pause |
| `{@18,30}` | put the cursor at row 18, column 30 |
| `{/}` | next item of a menu; keep the number of items |
| `{x06}` and similar | control byte; keep it where it is. At the start of a UW2 menu, the first is the width in columns and the second the number of items |
| `%s` `%d` | filled in by the game; must stay, **in the same order** |
| `$n` `$r35` `$d21` | UW2 story variables; may move or be left out |

### Length

- `max_bytes` empty: no limit per line. All such lines of a file share one space, and
  `build` tells you what is left or how much is missing. Equal lines are stored once.
- `max_bytes` set: a name, label or line with a fixed size. A Latin letter takes 1 byte.
- Text on screen: a Latin letter is 1 column, a Japanese character 2. The games break lines
  in the middle of words. Put in `\n` yourself, or set `wrap` for a file (see below).
- Short labels are often padded with spaces to line up in columns. Keep their width.
- Sizes of the common text boxes, in columns by rows. One letter more and the game breaks
  the line itself, often in front of the last letter or full stop.

  | Where | Size |
  |---|---|
  | UW1 message box in town | 40 x 3 |
  | UW1 message box at sea | 16 x 3 |
  | UW1 orders menu | 12 wide |
  | UW2 conversations (`d0_message_dat`, `d1_snrmes_*`, `d1_end_exe`) | 25 x 5 |
  | UW2 item and discovery descriptions (`d0_item_mes`, `d2_data2_lzw_1`) | 23 x 6 |
- Some lines are glued together by the game or used in several places. Check in the game.
- The UW1 intro (`d0_open_exe.csv`) erases a fixed area between pages. Keep its first six
  lines within 62 columns and the later ones within 46, or the end of a line stays behind.
- In UW2, hero and sailor names exist twice: in `d0_main_exe.csv` and `d0_data1_lzw_15.csv`.

### The window's texts

`window.csv` holds the window title, menus, settings window and questions. `&` underlines the
next letter, which becomes its Alt key; `%d` must stay. The rows marked "added by the toolkit"
are the labels of the "Screen" menu, already in English. These texts have no byte limit (200
characters at most) and can use any letter, but keep the ones in the settings window short.

### Accents

Letters listed under `letters` in `games/uw1.toml` / `uw2.toml` can be used directly. Up to
58 are possible; change the list for your language. They take the place of half-width
katakana, so Japanese lines that use those look odd until they are translated.

### Word wrap

Add `wrap = 36` to a `[[file]]` entry in the `.toml` to break its translated lines at spaces
after 36 columns. Your own `\n` are kept. `$n`, `$s` and `%s` count as 12 columns.
`rows = 5` also makes the build refuse lines that need more than 5 rows.

The story of Uncharted Waters 2 (`d1_snrmes_*.csv`) is already set to its text box, 25
columns by 5 rows.

## Saves

- **Uncharted Waters 2 keeps its story text in the save.** Creating a User Disk copies the
  chosen hero's story onto it. After changing `d1_snrmes_*.csv`, create a new User Disk to
  see the change; games already in progress keep the text they started with.
- The games write a save to the PC only when its disk is swapped out or the game is closed
  normally. Killing the process loses it.

Starting a new game in Uncharted Waters 2 (disks are chosen in the window's menus
"Drive 1" and "Drive 2"). **This erases the saves on the User Disk:**

1. At the first disk prompt, put Disk C in drive 2 and press Enter.
2. Pick a hero. Choose "Stop" to keep the name.
3. Put the User Disk in drive 2, then Disk B and Disk C in drive 1, each
   when asked. Copying takes about half a minute.
4. Return to the title, start again with the User Disk in drive 2, and pick "Start New Game".

## Steam on Linux

Set these launch options for both games:

```
HOST_LC_ALL=ja_JP.UTF-8 LC_ALL=ja_JP.UTF-8 WINEDLLOVERRIDES="ddraw=n,b" %command%
```

Without the first two, all Japanese text is garbled. Without the last, the translation is not
loaded. `uwtl.log` in the game folder says what happened at the last start.

## Sharing a translation

Share `ddraw.dll` and `translation.dat`, always both together: a file from an older version
of this toolkit does not work with a newer one. `translation.dat` holds only the changed pieces of the
disks. For UW2 that includes whole repacked archives, so it contains game text that has not
been translated yet; keep that in mind for unfinished translations. Never share the
`work`, `originals` and `translations` folders: they hold the game's data and text.

## Tests

`python3 -m pytest tests` in the `toolkit` folder. Most need the disks in `work`.

## Not covered

- Text drawn as pictures: logos, title screens, some buttons, and the red scrolling
  prologue at the start of Uncharted Waters 1.
- UW2's disk C tools (`INSTALL.EXE`), which the Steam version does not use.
