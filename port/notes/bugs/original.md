# Bugs of the original game

These are in the GameCube game too: they were seen in Dolphin with the original disc. The port is meant to play like the original, so they are not fixed. A fix could be an [option](../../qol/README.md), off by default.

A bug that nobody has confirmed in Dolphin yet stays in the list of [open bugs](README.md).

## O001: a second Vyse in Nasr

In the cutscene of the attack (`me013b` to `me013d`), a small second Vyse stands in the doorway at the top of the stairs.

`me013bf29` hides the player and goes to `me013d`. Loading the area creates the player again, visible, in the doorway. `me013df30` shows Vyse as actor 30000 and never hides the player.

A fix would hide the player while a cutscene has its own Vyse.
