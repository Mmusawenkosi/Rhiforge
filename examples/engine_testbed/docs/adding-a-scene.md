# Adding a scene

1. Add `scenes/MyScene.hpp` and `.cpp`, implementing `Scene`. `ClearTriangle` is the worked example.
2. Start the `.cpp` with a comment: what it proves, what it needs, parameters, expected output.
3. In `Supported`, return false with a reason when a capability is missing.
4. Advance time only in `Update(dt)`. No wall clock, input or unseeded random numbers.
5. `Teardown` destroys everything `Setup` created.
6. Add it to `scenes/Registry.cpp` and to the source list in `CMakeLists.txt`.
7. Create the reference, look at it, commit it: `testbed --test my_scene --update-references`.
