Build the bundled runtime with a system C++17 compiler and ar:

    bash task_support/run.sh baseline

The baseline uses the real JSON parser, Armature animation, bones, mesh deform state and Slot callbacks. The recording adapter does not draw pixels or provide any display transition implementation.

Target mode expects tests/display_dissolve.cpp and examples/display_dissolve.cpp. It rebuilds all runtime .cpp files, runs Geometry/Redirect/Lifetime registered checks, executes the example and runs the original baseline. RapidJSON headers are bundled; licenses are LICENSE and 3rdParty/rapidjson/LICENSE, with original per-file notices retained. reference/SFMLSlot.cpp is an unbuilt upstream rendering reference.
