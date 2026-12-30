# 0001: Start on Software and Null, keep SDL in one file

**Decision:** step 1 targets the backends that need no GPU, and only `PlatformSdl.cpp` includes SDL.
**Why:** the same loop runs in CI without a window, and a platform fix stays in one place.
