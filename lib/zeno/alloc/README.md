# Zeno alloc builtin package

Stage0 treats this directory as the reserved `alloc` declaration package.
It records owning collection, string, box, and shared-owner signatures plus
allocator runtime requirements. Its Zeno source surface is declaration-only;
stage0 native builds provide concrete allocator and collection runtime objects.
