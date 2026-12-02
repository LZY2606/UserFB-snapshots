# Copyright (c) 2026 uBPF contributors
# SPDX-License-Identifier: Apache-2.0

add_executable("ubpf_helper_effects_example"
  helper_effects_example.c
)

target_link_libraries("ubpf_helper_effects_example"
  PRIVATE
    "ubpf"
)
