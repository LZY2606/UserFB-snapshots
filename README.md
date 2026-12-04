This workspace contains the glTF loader, scene, animation, mesh and renderer source closure from ClayGL. Source modules are loaded directly by Node using task_support/loader.mjs; no build or npm installation is required.

Run `bash task_support/run.sh baseline` for the original loader/TRS and real skin palette upload entry. This headless check does not create a WebGL context or verify pixels.

Run `bash task_support/run.sh target` after adding the requested feature, test and example. Baseline describes the original missing feature and is a starting-state diagnostic, not a target requirement.
