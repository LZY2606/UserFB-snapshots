#!/bin/sh
set -eu
mkdir -p .task-build
rm -f .task-build/*.o .task-build/libemu.a
for file in src/*.c src/functions/*.c src/environment/*.c src/environment/win32/*.c src/environment/linux/*.c; do
  name=$(printf '%s' "$file" | tr '/.' '__')
  cc -std=gnu99 -fgnu89-inline -D_GNU_SOURCE -Iinclude -Isrc -Wno-pointer-to-int-cast -Wno-int-to-pointer-cast -Wno-deprecated-declarations -c "$file" -o ".task-build/$name.o"
done
ar rcs .task-build/libemu.a .task-build/*.o
