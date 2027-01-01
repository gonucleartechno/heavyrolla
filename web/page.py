#!/usr/bin/env python3
"""Writes docs/play/index.html: an FM-1 to play in the browser. All the
places are in hundredths of the FM-1's width, so it is one drawing at any size."""
import os
W = [0, 2, 4, 6, 7, 9, 11, 12, 14, 16, 18, 19, 21, 23, 24, 26]
FX = ["Braker", "Stutter 16", "Stutter triplet", "Stutter 32", "Pitch down", "Pitch up", "Gate", "Filter down", "Filter up", "Mangle", "Flange", "Deep flange", "Half speed", "Bitcrush", "Echo", "Reverse"]
at = lambda x, y, w, h: f'style="left:{x:g}cqw;top:{y:g}cqw;width:{w:g}cqw;height:{h:g}cqw"'
out = []
def knob(x, y, name, does, attrs, low, high):
    out.append(f'<span class="name" style="left:{x - 6:g}cqw;top:{y - 5.4:g}cqw">{name}</span>'
               f'<div class="knob" role="slider" tabindex="0" title="{does}" aria-label="{name}: {does}" aria-valuemin="{low}" aria-valuemax="{high}" {attrs} {at(x - 2.55, y - 2.55, 5.1, 5.1)}></div>')
def button(n, x, y, w, h, name, does, key):
    plain = name.replace("<br>", " "); label = f'{plain}: {does}' + (f' ({key})' if key else "")
    data = f'data-button="{n}"'
    extra = ' disabled' if not does else f' title="{label}"'
    out.append(f'<button type="button" class="b b{n}" {data} aria-label="{label if does else name + ": not used"}"{extra} {at(x, y, w, h)}><span>{name}</span></button>')
def key(n, x, y, w, h, label, hint): out.append(f'<button type="button" class="k" data-key="{n}" title="{label} ({hint})" aria-label="{label}" {at(x, y, w, h)}><i></i><kbd>{hint}</kbd></button>')
knob(10.6, 11, "MASTER", "volume", "data-volume", 0, 100); knob(21.4, 11, "SELECT", "colour", 'data-turn="0"', 0, 7)
knob(10.6, 21.4, "PRESETS", "tempo", 'data-turn="6"', 60, 240); knob(21.4, 21.4, "ALGORITHM", "blend", 'data-turn="1"', 0, 100)
for i, does in enumerate(("low pass or high pass", "mangle or snare roll", "stretch or flanger", "slow siren or fast siren")): knob(61.3 + i * 10.2, 11, f"KNOB{i + 1}", does, f'data-fx="{i}"', -100, 100)
out.append(f'<div class="well" {at(5.2, 26.2, 21.6, 5.8)}></div><div class="well" {at(57, 17.2, 38.6, 14.2)}></div><div class="well" {at(3.6, 34.6, 92.8, 24.6)}></div>')
button(0, 6.3, 27.3, 9.2, 3.6, "OCT-", "steer left", "left arrow"); button(1, 16.5, 27.3, 9.2, 3.6, "OCT+", "steer right", "right arrow")
rows = [(2, "FX", "random FX", "R"), (3, "SEL", "", ""), (4, "ENV", "", ""), (5, "LFO", "", ""), (6, "EDIT", "FX knobs off", "E"), (7, "GLO", "drive", "up arrow"),
        (8, "HOME", "random warp", "W"), (9, "SAVE", "save a break, then press a top key", "Q"), (10, "ARP", "", ""), (11, "SEQ", "", ""), (12, "PLAY<br>STOP", "start or stop", "space"), (13, "REC", "reverse", "down arrow")]
for i, (n, name, does, k) in enumerate(rows): button(n, 58.25 + i % 6 * 6.13, 18.5 + i // 6 * 6.2, 5.4, 5.2, name, does, k)
step, x0 = 5.7, 4.4
blacks = [k for k in range(27) if k not in W]
for i, k in enumerate(blacks): key(k, x0 + sum(w < k for w in W) * step - 2.2, 35.9, 4.4, 10.3, f"Jump to break {i + 1}", "1234567890-"[i])
for i, k in enumerate(W): key(k, x0 + i * step + .55, 47.4, 4.6, 10.7, FX[i], "ASDFGHJKZXCVBNM,"[i])
html = '''<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1, viewport-fit=cover">
<!-- Already dark: dark mode extensions, please leave it as it is. -->
<meta name="color-scheme" content="dark">
<meta name="theme-color" content="#0d100e">
<meta name="darkreader-lock">
<title>Play HEAVY ROLLA in your browser</title>
<meta name="description" content="Drive a battle-tank over 180 breakbeats: the HEAVY ROLLA firmware for the M-VAVE FM-1, running in your browser.">
<meta property="og:title" content="Play HEAVY ROLLA in your browser">
<meta property="og:image" content="https://gonucleartechno.github.io/heavyrolla/card.png">
<link rel="icon" href="../card.png">
<!-- Written by web/page.py: every control's place is a share of the FM-1's width. -->
<style>
  :root { color-scheme: dark; --green: #67ff7b; }
  html { background: #0d100e; }
  @media (prefers-color-scheme: dark) { html { background: #0d100e; color: #c6cec8; } }
  * { box-sizing: border-box; -webkit-tap-highlight-color: transparent; }
  body { margin: 0; min-height: 100dvh; background: #0d100e radial-gradient(ellipse at 50% 0, #26302a, #0d100e 70%) no-repeat; color: #c6cec8; font: 15px/1.55 "Helvetica Neue", Helvetica, Arial, sans-serif; display: flex; flex-direction: column; align-items: center; padding: 0 10px 40px; }
  header { width: 100%; max-width: 1180px; display: flex; justify-content: space-between; align-items: center; padding: 12px 4px; }
  h1 { font-size: 16px; letter-spacing: .05em; margin: 0; color: #fff; } a { color: var(--green); }
  a:focus-visible, button:focus-visible, .knob:focus-visible { outline: 2px solid var(--green); outline-offset: 2px; }
  .fm1 { container-type: inline-size; width: min(100%, 1180px, calc((100dvh - 110px) * 1.61)); flex: none; }
  .body { position: relative; height: 62cqw; border-radius: 4.4cqw; background: #2c322a; box-shadow: 0 1.2cqw 3cqw #000a; user-select: none; -webkit-user-select: none; -webkit-touch-callout: none; }
  .body > * { position: absolute; }
  /* A picture, not a background: dark mode extensions strip backgrounds. */
  .camo, .shade { left: 0; top: 0; width: 100%; height: 100%; border-radius: inherit; pointer-events: none; }
  .shade { background: linear-gradient(#fff1, #0000 30%, #0004); box-shadow: inset 0 .25cqw .2cqw #5a5d6180, inset 0 -.5cqw .5cqw #0009; }
  .name { width: 12cqw; text-align: center; font-size: 1.35cqw; line-height: 1.5; font-weight: 600; letter-spacing: .06em; color: #c3c7ca; }
  .well { border-radius: 1.6cqw; background: #17181a; box-shadow: inset 0 .2cqw .5cqw #000c, 0 .08cqw 0 #46484b; }
  .glass { left: 29.6cqw; top: 4.9cqw; width: 25.4cqw; height: 25.4cqw; border-radius: 1.7cqw; background: #050506; box-shadow: inset 0 0 0 .14cqw #3c3f42, inset 0 0 1cqw #000; }
  canvas { left: 30.7cqw; top: 6cqw; width: 23.2cqw; height: 23.2cqw; image-rendering: pixelated; background: #000; touch-action: manipulation; cursor: pointer; }
  #message { left: 30.7cqw; width: 23.2cqw; top: 15cqw; margin: 0; text-align: center; font-size: max(1.3cqw, 11px); color: var(--green); background: #000c; }
  .knob { --turn: 0deg; border-radius: 50%; cursor: grab; touch-action: none; background: radial-gradient(circle at 42% 34%, #3c3e41, #17181a 62%); box-shadow: 0 0 0 .5cqw #1a1b1d, 0 .7cqw 1cqw #000a; }
  .knob::after { content: ""; position: absolute; left: calc(50% - .17cqw); top: 7%; width: .34cqw; height: 30%; border-radius: 1cqw; background: #f4f6f7; transform-origin: 50% 143%; transform: rotate(var(--turn)); }
  .knob.down { cursor: grabbing; }
  button { font: inherit; border: 0; padding: 0; margin: 0; cursor: pointer; touch-action: none; }
  .b { border-radius: .8cqw; background: linear-gradient(#333538, #292b2d); box-shadow: inset 0 .12cqw 0 #55585c, 0 .35cqw .4cqw #000b; color: #8d9296; font-size: 1.32cqw; line-height: 1.15; font-weight: 700; letter-spacing: .03em; }
  .b12 { font-size: 1.15cqw; color: #4f9a5c; } .b13 { color: #b0453d; }
  .b:disabled { color: #606468; cursor: default; }
  .b.lit { color: #fff; text-shadow: 0 0 .7cqw #9fd0ff; } .b12.lit { color: #6dff86; text-shadow: 0 0 .8cqw #35ff5a; } .b13.lit { color: #ff6b5e; text-shadow: 0 0 .8cqw #ff3b2b; }
  .b.down { transform: translateY(.22cqw); box-shadow: inset 0 .2cqw .4cqw #000a; }
  .k { border-radius: 2.3cqw; background: linear-gradient(#3b3d40, #2b2d2f); box-shadow: inset 0 .16cqw 0 #5f6266, inset 0 -.3cqw .3cqw #0006, 0 .45cqw .5cqw #000c; }
  .k i { position: absolute; left: calc(50% - .24cqw); top: 20%; width: .48cqw; height: 50%; border-radius: 1cqw; background: #76797d; }
  .k.lit i, .k.down i { background: #fff; box-shadow: 0 0 .5cqw #fff, 0 0 1.6cqw .2cqw #a9d4ff; }
  .k.down { transform: translateY(.25cqw); box-shadow: inset 0 .2cqw .5cqw #000a; background: linear-gradient(#303234, #2b2d2f); }
  .k kbd { position: absolute; left: 0; right: 0; bottom: 8%; font: 600 1.05cqw "Helvetica Neue", Helvetica, Arial, sans-serif; color: #999da1; display: none; }
  @media (hover: hover) and (pointer: fine) { .k kbd { display: block; } }
  .help { max-width: 760px; margin: 20px 0 0; text-align: center; } .help b { color: #fff; }
  .sheet { display: block; width: min(100%, 760px); margin-top: 20px; } .sheet img { display: block; width: 100%; height: auto; border-radius: 12px; }
  .turn, .touch { display: none; }
  @media (hover: none), (pointer: coarse) { .mouse { display: none; } .touch { display: block; } }
  @media (max-width: 600px) and (orientation: portrait) { .turn { display: block; color: #fff; } }
  @media (max-height: 500px) and (orientation: landscape) { header { display: none; } body { padding-top: 4px; } .fm1 { width: min(100%, calc((100dvh - 12px) * 1.61)); } }
</style>
</head>
<body>
<header><h1>HEAVY ROLLA</h1><a href="../">Get it for your FM-1</a></header>
<main class="fm1" aria-label="The FM-1"><div class="body">
<img class="camo" src="camo.png" alt=""><div class="shade"></div><div class="glass"></div><canvas id="screen" width="240" height="240" role="img" aria-label="The screen: a tank on a landscape of breakbeats"></canvas>
CONTROLS
<p id="message" role="status">Loading…</p>
</div></main>
<p class="help turn">Turn your phone sideways for a bigger FM-1.</p>
<p class="help mouse"><b>Space</b> to play, <b>arrow keys</b> to drive. Numbers jump to a break, and hold the letters on the keys for FX. Drag the knobs, or scroll over them.</p>
<p class="help touch">Press <b>PLAY</b>, then hold <b>GLO</b> to drive and <b>OCT− OCT+</b> to steer. Top keys jump to a break, and hold the bottom ones for FX.</p>
<a class="sheet" href="../controls.svg"><img src="../controls.svg" width="1600" height="720" alt="What the controls do: steer with OCT− and OCT+, drive with GLO, reverse with REC. Top keys jump to a break, bottom keys are FX while held."></a>
<script src="core.js"></script>
<script src="play.js"></script>
</body>
</html>
'''.replace("CONTROLS", "\n".join(out))
open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "../docs/play/index.html"), "w").write(html)
