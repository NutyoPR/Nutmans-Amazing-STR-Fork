# Remote corpse synchronization

The game kills an actor by performing its death actions (kActionDeath, kActionDeathWait,
kActionRagdollInstant from BGSDefaultObjectManager) through ActorMediator::PerformAction.
HookPerformAction drops every action of a remote actor that isn't replayed from its owner,
so a remote NPC's copy used to be dead without its behavior graph ever leaving its living
pose. Those three actions now always reach a remote NPC's graph (players excluded, not sent
over the network), whichever path kills the copy: Kill() from the owner's death, a zero
health sync, a late joiner loading the body, or a local killing blow.

The remote component retains the canonical dead/alive state even without loaded 3D.
Spawning and reconciliation defer NPC death until a high process, middle process,
loaded node and ready animation graph are available. Zero-health broadcasts use the
same path. Death notifications update pending spawns, including those without a form
component. Ownership grants that would kill an unready actor are declined.

For dead NPCs, movement snapshots still synchronize position, but do not overwrite
the animation graph. Queued actions are discarded without
resetting the differential decoder. Already-dead actors are not resurrected to repair
their pose; this patch prevents premature death and subsequent living animation replay.

## Essential and protected NPCs

Zero health isn't death for them: they go down and may get back up, for example as a boss's second phase. The copy goes
down too, but `RemoteComponent::IsDead` stays false, so it keeps replaying its owner's animations. Only the owner's death
state kills it (`Kill`), which first ends the copy's essential and protected flags: scripts end them on the owner's client
only.

Checked in Ghidra, Skyrim 1.7.104 (life state: bits 21-24 of actor+0xC8):

- KillImpl (37896, 0x1406A9E50) asks 0x140674030, which reads bits 18 (essential) and 19 (protected, unless the player is
  the killer) of actor+0x204. When the actor may not die, KillImpl puts it in life state 7 (down) instead.
- Before asking, KillImpl calls 0x140673F30 (37227), which sets both bits again from the actor's base (or its leveled base)
  and its quest aliases. Clearing them before the kill does nothing, so `KillMortal` hooks that function and clears them
  after it.
- KillImpl returns at once for an actor in life state 7: it calls vtable +0x4C8 (0x1406879A0) with 0, which counts 7 as
  dead. The script kill (0x140A0E5A0) sets life state 0 first, and so does `Kill`.
- The life state setter (37612, 0x140693200) turns 1 (dying) and 2 (dead) into 7 while bit 18 is set. That's why the
  flags aren't put back after the kill.
- The setter also sends TESEnterBleedoutEvent, so scripts hear of it on every client.
- 0x1406C68A0 gets an actor in life state 7 up when its health rises to 1 or more. `UpdateDown` does the same, since it
  isn't proven that the health sync reaches it.

The setter's bleedout actions are dropped for remote NPCs. What the body shows is its owner's replayed actions, so the
"left bleedout" log line only proves the life state. The action replay leaves life state 7 alone, both ways.

A local hit stops at 1 health on the copy of an essential or protected NPC: its owner decides. Another player's killing hit
on a protected NPC kills it at the owner, like the local player's own.

## Binary evidence

Read-only Ghidra MCP, Skyrim SE 1.6.1170 unpacked database, image base 0x140000000.
Address Library script maps ID 37896 to 0x1406972D0 (KillImpl).
The decompiled routine has an early virtual-state check at vtable +0x4C8 and returns
when that check succeeds. Its physical-body branch checks:

```c
lVar12 = param_1[0x1f];
if (((lVar12 == 0) || (*(char *)(lVar12 + 0x137) != 0)) || (lVar10 == 0)) {
    FUN_14068e640(param_1);
    *(uint *)(param_1 + 0x1d) |= 0x800;
} else {
    // loaded-body death processing
}
```

`lVar10` comes from 0x1402E5770, which returns the cached loaded node or the pointer
at [actor+0x68]+0x68. The repository already asserts AIProcess::movementType at 0x137;
CommonLibSSE-NG names this byte processLevel and defines high as zero. No offsets or
hooks were added. Requiring a ready animation graph is a conservative source-level
guard; it is not proven sufficient by the decompilation. This part wasn't
checked again in Skyrim 1.7.104, so equivalence remains assumed.

## In-game verification still required

- Player 1 owns an existing dead NPC near Embershard Mine; player 2 approaches and
  must see a lying, lootable corpse without idle animations.
- Repeat with player 2 leaving/re-entering, joining late, and receiving ownership.
- Kill a living remote NPC while player 2 is loading its cell.
- Verify a genuine respawn permits normal animation again; player death is unchanged.
- Confirm corpse loot/equipment and ordinary living NPC animations still work.

Compilation does not establish that these gameplay checks pass. Previously saved
standing corpses may still need a normal game reload; no forced resurrection is used.
