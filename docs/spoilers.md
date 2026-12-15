# Spoilers: engine features that are part of the game's surprises

> **This page contains spoilers.** It describes things the game does with
> the engine, outside a normal visual novel's text and pictures, and how
> the rewritten engine handles them. It does not tell the story, but knowing
> these features in advance changes how the game is experienced. Read it
> after playing.

## What the scripts ask of the engine

- **Restarting the game.** The scripts save their global state, cut the
  sound and call `RebootRequest()`. The original (read in the executable)
  hides its window, waits 3 seconds, then at the end of the frame destroys
  every engine object and the Squirrel machine and starts `main.nut` again,
  in the same process. The rewritten engine does the same: window hidden for
  3 s (a black screen on Android), the script host destroyed, the engine's
  state reset, a new host, `main.nut`. Checked on a Mac for every scene that
  does it, and on the emulator for one of them.
- **Deleting saves.** At some points the scripts delete the files of the
  save slots (`FileDelete`). The engine deletes them for real, as the
  original does, but only files inside the save folder. This is one more
  reason to keep a copy of your saves.
- **Closing the game.** Some endings end the program (`ExitGame`). The
  player quits; on Android the app's process ends, so that the next launch
  starts from scratch.
- **Web pages after an ending.** A title-screen button opens a web page whose
  address depends on the ending reached; on Android it opens in the browser.
- **A phone keypad.** Some scenes show a phone on which the player dials a
  number; what follows depends on the number.
- **A choice without buttons.** One choice appears only after the cursor is
  moved to the left or right edge of the screen, which slides the pictures
  and brings up that side's option. With a touch screen this means dragging
  a finger to the edge of the screen; it is not recorded as tried on a
  phone.
- **Loops on purpose.** Some scenes start again by themselves until the
  player goes back to the title and chooses differently; some dead ends wait
  forever with the menu unlocked, so that the player loads a save. The right
  click menu has its own lines in these scenes.
- After the first restart, each new game was seen going from the start
  straight back to the title screen. Whether the Windows game does the same
  was not compared.

## What was checked

- 13 scene files end by closing the game, and 8 by restarting it; all were
  run, alone or in play.
- The final choice and the true endings were run only by starting their
  scenes directly; the endings that close the game and the dead ends were
  not reached through normal play by the automatic player.
- The keypad scenes were passed by writing the dialled number into the
  game's variable and pressing the call button, not by pressing the keys.
