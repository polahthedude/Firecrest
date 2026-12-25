# Control schemes (Wii)

Help & Options, Controls lists the three schemes; **selecting one puts it in use at once**. Each row says what it is held with and whether that is
plugged in. Under them, **Button Layout** shows every scheme's buttons (a tab each, only to look at, with a button to use that one) and **Settings**
the settings of the scheme in use. **Only selecting a scheme there changes it** (since 2026-12-17: the - and 1 / - and X shortcut is gone, as it was easy to press by
accident with - and 1 doing other things in menus). A scheme's Remote features (pointing in play, speaker, rumble, gyro, board walking) work only while it is the one in use. The choice and its settings are saved in
`falcon_options.txt` (`controlScheme`, `controlGyro`, `controlGyroSpeed`, `controlLean`, `controlHop`, `controlSpeaker`, `controlRumble`). The GameCube pad works in all of them.

**Help & Options, Controller Mapping** changes the buttons (since 2026-12-22): a tab a scheme, a row an action. Select a row, let go, and press the
new button (hold - and press another for the two together); after 6 s without one it stays as it was. A button that did something else swaps with it, so
nothing is ever left without one. It is for playing only: menus keep their buttons, and the sticks, HOME, the board and the GameCube pad are not in it.
Saved as `controlMapClassic`, `controlMapStandard` and `controlMapActive` (only what was changed). The console look has no Key Binds screen any more, and the Wii
no longer reads key binds from the options file: the controllers press the game's own keys, so a changed key left a button dead. The PC look still has it.

The schemes' own buttons are one table each in `src/platform/control_schemes.cpp`; `padBindings()` puts the changes over them, and the game, the menus (Button Layout,
Controller Mapping), the loading tips and the row of hints while playing all read that. `ports/wii/platform_wii.cpp` reads the controllers.

| | Classic | Standard | Active |
|---|---|---|---|
| Held | Classic Controller | Wii Remote + Nunchuk | Wii Remote, standing on the Balance Board |
| Walk | left stick | Nunchuk stick | lean |
| Sprint | forward twice | stick to its rim | lean further forward |
| Look | right stick | point (sensor bar or gyro) | point (sensor bar or gyro) |
| Jump | A | A | hop, or Down |
| Mine, attack | ZR | B | B |
| Use, place | ZL | Z | A |
| Sneak | B (on/off; flying, swimming or riding only while held, since 0.17.0) | C | 1 (tap: on/off, hold: while held) |
| Hotbar | L, R | Left, Right | Left, Right |
| Inventory / crafting | X / Y | Up / 2 | Up / 2 |
| Drop | Down | Down | - and Down |
| Camera | Up | 1 | - and Up |
| Pause / players | + / - | + / - | + / - |
| HOME Menu | HOME (either one) | HOME | HOME |
| Centre the gyro | | - and A | - and A |

**Active is open-ended.** The Remote alone has just enough buttons, with drop and camera behind -. A Nunchuk plugged in is used already: Z
jumps, C sneaks and its stick walks as well.

## Gyro

Needs Wii MotionPlus (built into a Wii Remote Plus). Without one the sensor bar points, and the menu says so. libogc can only turn the
MotionPlus on with the Nunchuk behind it silent, so two of its calls are wrapped to ask for the mode that sends both. The sensor's resting
offset is learnt whenever the Remote is still for most of a second.

The Settings page of a gyro scheme calibrates it: **Calibrate Gyro** forgets the offset (the status line says to hold the Remote still until it
is learnt again), **Recentre Pointer** puts the pointer back in the middle (also the Remote's recentre button while playing), **Gyro
Speed** is how far the Remote turns to reach the screen's edge (32 to 8 degrees), and **Mirror Gyro** swaps left and right for a Remote or
an emulator that counts the turn the other way.

## Crosshair

In Standard and Active the crosshair is where the Remote points (sensor bar or gyro), not fixed in the middle; the camera still turns only
while the pointer is outside the middle third, as before. Everything the player aims goes through the crosshair: the targeted block and its
outline, hitting, using and placing, and a bow, crossbow, trident, snowball or rod when it is let go (`lookThrough` in `render/camera.hpp`: the
ray from the camera through that pixel, with the camera's field of view, within the usual reach). The game does it by turning the player's look
to the crosshair's while that code runs (`GameSession::Aimed`), so the camera, walking and what a server sees between clicks are unchanged.
Pointing off the screen leaves the crosshair where it was. Classic, third person and the PC keep the middle, and so does online play
(a server that does not say its brand is "falcon...": the server checks the aim by the player's look).

## The Remote's speaker and rumble

In Standard and Active, the sounds of the player's own hands, mouth and pockets play from the Remote and not the TV, each with a short rumble:
menu clicks, digging, eating and drinking, picking things up, hitting, being hurt, bows, rods (a bite is the longest rumble), thrown things,
shields, a tool breaking, and the held item used on a block (a bucket, flint and steel, a brush). The world stays on the TV: blocks breaking
and being put down, footsteps, splashes, chests, mobs, and the same items used by a dispenser. `remoteCue` (`src/platform/control_schemes.cpp`)
is the table, one row a sound with its rumble.

Settings has **Remote Speaker** (a volume; at 0 these sounds go back to the TV) and **Rumble**. In the Classic scheme, or with a Classic Controller plugged in,
the Remote is not in the player's hand, so it does neither. The speaker plays 6000 samples a second in 4-bit ADPCM, so sounds are thinner than on the TV (at 3000, tried until 2026-12-17, they were muddy); quiet ones are
lifted, and one longer than 1.5 s fades out there. The game's own volume sliders apply to it as well.

A real Remote through Dolphin needs "Enable Speaker Data" ticked in Dolphin's controller settings to be heard.

Speaker packets go straight to Bluetooth (`sendRemotePacket`), not through libwiiuse's command queue: a command leaves that queue only when
the Remote acknowledges it, and the Remote never acknowledges speaker data, so until 2026-12-17 the first packet stuck there and blocked the
rest of the sound and every rumble change after it (silent speaker, one rumble, on a real or emulated Remote).
The motor goes straight to Bluetooth too (`__wrap_wiiuse_rumble`, a report that asks no answer): libwiiuse sends it as a command that
waits for the Remote's answer, and a 3rd-party Remote through passthrough never gave one (2026-12-17: queue stuck on report 11 at the
first rumble). A refused send or a stuck queue is logged in game.txt as `[controls] Remote: Bluetooth refused ...`.
A speaker packet waits for the next tick while the Bluetooth adapter has fewer than 2 places free (`bluetoothRoom`, lwbt's acl_max_pkt):
under the speaker's stream libogc's count went below 0 to 65535 and it flooded the adapter, after which nothing reached the Remote.
**State, 2026-12-17:** through Dolphin's passthrough (an Intel adapter; Ty's TP-Link Realtek one is refused), a 3rd-party Remote keeps its
sound, rumble and pointer through play. Ty's official Remote Plus (RVL-CNT-01-TR) has sound and rumble in Falcon and the Wii Menu through
another adapter; through the first one it had neither, in Falcon or (at times) at all, so the adapter was at fault there. Its pointer was jumpy until the Nunchuk was replugged, because the camera took the no-extension data layout before the Nunchuk
had said what it was. The layout is now chosen again, once the camera is on, whenever what is plugged in changes (`wiiuse_set_ir_mode`); not yet retried.

**A real Remote through Dolphin (2026-12-17):** rumble works. Its pointer came and went because libogc keeps a data format only for a
Remote already connected, and the game set it once at start; a real Remote connects later and got buttons only, camera off (game.txt:
`camera off ..., dots 0`). The format is now set each time a Remote connects; not yet retried on Ty's Remote. Its speaker is silent
through Dolphin; test that on a real Wii.

## Balance Board

The first steady second on it weighs the player and takes where they stand for the middle ("Weigh Me Again" does it over). Stepping off
stops everything.

## Tested

- `tests/test_client_controls.cpp`: the tables, the gyro's packets and offset, the board's weighing, leaning, hopping and stepping off.
- Dolphin, with scripted controllers (`ports/wii/test_inputs/*.ini`, `run_dolphin.ps1 -Wiimote`): Classic, and Standard with the gyro.
  `remote_sound.ini`: the speaker and rumble (digging, eating, a menu click).
  `free_aim.ini`: the crosshair and the block outline off the middle by the sensor bar. The free crosshair on a real Remote is not tested.
- **Not tested:** real hardware, and the Balance Board outside the PC tests (Dolphin only passes a real one through). The lean and hop
  thresholds in `BoardWalker`, the gyro's speed, and the speaker's loudness and rumble lengths are estimates to tune on a real board and Remote.
