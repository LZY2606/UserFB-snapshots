# corridor

Trip-corridor buffering for the map service. The geometry kernel is a vendored
copy of Clipper2 2.0.1 (`Clipper2Lib/`, Boost Software License, see `LICENSE`);
`corridor/` holds the synthetic trip generators and the benchmark we use to
watch buffering cost.

    make lib      # build/libclipper2.a
    make bench    # buffer a long trip and a fleet of short trips at two sizes
