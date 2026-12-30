# RHI P0: ship-blocking correctness

| Item | Change | Automated check |
|---|---|---|
| D3D12 uploads and state | Fence-waited GPU-only writes; per-list state tracking with barriers resolved at submit | `D3D12StateTrackerTests`, `D3D12SmokeTests` |
| Viewport / scissor | Every pass starts full-target on every backend | `BackendSmokeTests` |
| Device loss | Teardown releases all D3D12 objects; `Present` detects removal | `BackendSmokeTests` (injected), `D3D12SmokeTests` (`RemoveDevice`) |
| CI backend matrix | `backend-smoke` job + D3D12 on WARP | `.github/workflows/ci.yml` |

P0 is done when these tests and CI pass, and the drills below pass on real hardware.

## Manual drills (run TitanForge on each backend)

1. Sleep the machine for a minute, then wake it. Rendering resumes.
2. Update or restart the GPU driver (Win+Ctrl+Shift+B restarts it) while the game runs.
3. Force a TDR on D3D12 (`dxcap -forcetdr`, from an elevated prompt). The app recovers without restarting.

## Known limits

- D3D12 buffers are not state-tracked: copying INTO a GPU-only buffer after the same command list has
  already read it needs a barrier that is not emitted.
- Uploads must not run concurrently with `Submit` from another thread.
