mkdir -p .task-build
CXX=${CXX:-c++}
flags=(-std=c++17 -O2 -I. -Iinclude -Idependencies/glm)
"$CXX" "${flags[@]}" checks/baseline.cpp -o .task-build/baseline
prod=(); if compgen -G 'src/*.cpp' > /dev/null; then prod=(src/*.cpp); fi
