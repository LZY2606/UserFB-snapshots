#include <MaterialXGenGlsl/Sensitivity.h>
#include <MaterialXGenGlsl/GlslShaderGenerator.h>
#include <MaterialXCore/Document.h>
#include <MaterialXFormat/Util.h>
#include <MaterialXFormat/XmlIo.h>
#include <MaterialXGenShader/GenContext.h>
#include <MaterialXGenShader/Shader.h>
#include <MaterialXGenHw/HwConstants.h>
#include <iostream>

namespace mx = MaterialX;

static mx::DocumentPtr loadLibs()
{
    auto lib = mx::createDocument();
    mx::FileSearchPath paths;
    paths.append(mx::FilePath("."));
    mx::loadLibraries({"libraries"}, paths, lib);
    return lib;
}

int main(int argc, char** argv)
{
    std::string xmlFile = argv[1];
    mx::StringVec paths;
    for (int i = 2; i < argc; ++i) paths.push_back(argv[i]);

    auto lib = loadLibs();
    auto doc = mx::createDocument();
    doc->setDataLibrary(lib);
    mx::readFromXmlFile(doc, xmlFile);
    std::string why;
    if (!doc->validate(&why)) { std::cout << "VALIDATE FAIL: " << why << "\n"; return 1; }

    auto gen = mx::GlslShaderGenerator::create();
    mx::GenContext c(gen);
    mx::FileSearchPath p; p.append(mx::FilePath("libraries"));
    c.registerSourceCodeSearchPath(p);

    auto root = doc->getOutput("root");
    try {
        auto r = mx::GlslSensitivityGenerator::generate("probe", root, paths, c);
        std::cout << "=== parameterUniforms:";
        for (auto& u : r.parameterUniforms) std::cout << " " << u;
        std::cout << "\n=== pullbackDefinitions=" << r.pullbackDefinitions
                  << " pullbackCalls=" << r.pullbackCalls << "\n";
        std::cout << "=== PIXEL SOURCE ===\n";
        std::cout << r.shader->getStage(mx::Stage::PIXEL).getSourceCode();
        std::cout << "=== END ===\n";
    } catch (const std::exception& e) {
        std::cout << "SENS EXCEPTION: " << e.what() << "\n";
        return 2;
    }
    return 0;
}
