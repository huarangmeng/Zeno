# Zeno std builtin package

Stage0 treats this directory as the reserved hosted `std` declaration package.
It records thread, task, sync, and atomic signatures plus their independent
runtime requirements. Its Zeno source surface is declaration-only; stage0
native builds provide concrete thread/runtime objects while task and sync
implementations remain incomplete.
