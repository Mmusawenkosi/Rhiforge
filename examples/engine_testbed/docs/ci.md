# CI history

`.github/workflows/testbed.yml` runs on every push:

| Job | Does |
|---|---|
| `golden` | Golden images on Linux, Windows and macOS |
| `bench` | Software benchmarks of the parent and the new commit on one runner; fails if a median is over 15% slower |
| `web` | Builds the web testbed |

Each commit's numbers are kept as the artifact `bench-<sha>` (GitHub deletes artifacts after its
retention period). The comparison is printed in the job summary. Shared runners are noisy: re-run a
failed job before investigating, and tune the 15% from real data.
