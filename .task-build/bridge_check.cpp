#include "../tests/sensitivity.cpp"
#include <fstream>
#include <iostream>
#include <sstream>
int task_check(int value, const char*, const char*, int) { return value; }
int main(int argc, char** argv) {
    std::ifstream f(argv[1]);
    std::stringstream ss; ss << f.rdbuf();
    std::string src = ss.str();
    try {
        sens_test::GlslBridge bridge(src);
        std::cout << "PARSE OK functions=" << "?\n";
        auto out = bridge.run({});
        std::cout << "RUN root=(" << out[0] << "," << out[1] << "," << out[2] << "," << out[3] << ")\n";
    } catch (const std::exception& e) {
        std::cerr << "BRIDGE ERROR: " << e.what() << "\n";
        return 1;
    }
    return 0;
}
