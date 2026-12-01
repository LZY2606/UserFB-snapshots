#include <cmath>
#include <fstream>
#include <iostream>
#include <string>
int main(int argc, char** argv) {
    if (argc != 2) return 1;
    std::ifstream f(argv[1]);
    std::string magic;
    if (!(f >> magic) || magic != "LAYERED_FFD") return 2;
    int count = 0; double t, v;
    while (f >> t >> v) {
        if (!std::isfinite(t) || !std::isfinite(v)) return 3;
        ++count;
    }
    if (!f.eof() || count < 2) return 4;
    std::cout << "FFD_EXAMPLE_OK frames=" << count << '\n';
}
