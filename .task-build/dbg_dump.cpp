#include <MaterialXCore/Document.h>
#include <MaterialXFormat/Util.h>
#include <MaterialXFormat/XmlIo.h>
#include <MaterialXGenGlsl/GlslShaderGenerator.h>
#include <MaterialXGenShader/GenContext.h>
#include <MaterialXGenShader/Shader.h>
#include <MaterialXGenShader/ShaderGraph.h>
#include <MaterialXGenShader/ShaderNode.h>
#include <MaterialXGenShader/Nodes/CompoundNode.h>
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

static void dumpPort(mx::ShaderPort* p, const std::string& indent)
{
    std::cout << indent << "port name='" << p->getName() << "' var='" << p->getVariable()
              << "' type=" << p->getType().getName() << " path='" << p->getPath() << "'";
    if (p->getValue()) std::cout << " value='" << p->getValue()->getValueString() << "'";
    std::cout << "\n";
}

static void dumpGraph(mx::ShaderGraph* g, int depth)
{
    std::string ind(depth * 2, ' ');
    std::cout << ind << "=== GRAPH '" << g->getName() << "' ptr=" << (void*)g << " ===\n";
    std::cout << ind << "input sockets (" << g->numInputSockets() << "):\n";
    for (auto* s : g->getInputSockets()) {
        dumpPort(s, ind + "  IN-SOCK ");
        std::cout << ind << "    downstream conns: " << s->getConnections().size() << "\n";
    }
    std::cout << ind << "output sockets (" << g->numOutputSockets() << "):\n";
    for (auto* s : g->getOutputSockets()) {
        dumpPort(s, ind + "  OUT-SOCK ");
        if (s->getConnection())
            std::cout << ind << "    <- node '" << s->getConnection()->getNode()->getName()
                      << "' out '" << s->getConnection()->getName() << "' var=" << s->getConnection()->getVariable() << "\n";
    }
    for (auto* n : g->getNodes()) {
        std::cout << ind << "NODE '" << n->getName() << "' uid='" << n->getUniqueId()
                  << "' impl='" << n->getImplementation().getName() << "' isGraph=" << n->isAGraph() << "\n";
        for (auto* in : n->getInputs()) {
            dumpPort(in, ind + "  IN ");
            if (in->getConnection())
                std::cout << ind << "      conn -> '" << in->getConnection()->getNode()->getName()
                          << "'." << in->getConnection()->getName() << " var=" << in->getConnection()->getVariable()
                          << " (nodeParentGraph=" << (in->getConnection()->getNode()->getParent() == g) << ")\n";
        }
        for (auto* out : n->getOutputs()) {
            dumpPort(out, ind + "  OUT ");
            std::cout << ind << "      downstream inputs: " << out->getConnections().size() << "\n";
        }
        auto* cnode = dynamic_cast<const mx::CompoundNode*>(&n->getImplementation());
        if (cnode && cnode->getGraph()) {
            dumpGraph(cnode->getGraph(), depth + 1);
        }
    }
}

int main(int argc, char** argv)
{
    std::string xmlFile = argv[1];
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
    std::cout << "root type=" << root->getType() << " nodename=" << root->getAttribute("nodename")
              << " output attr=" << root->getAttribute("output") << "\n";

    try {
        auto shader = gen->generate("dbg", root, c);
        auto& ps = shader->getStage(mx::Stage::PIXEL);
        std::cout << "---- PUBLIC UNIFORMS ----\n";
        auto& u = ps.getUniformBlock(mx::HW::PUBLIC_UNIFORMS);
        for (size_t i = 0; i < u.size(); ++i) dumpPort(u[i], "  U ");
        std::cout << "---- PIXEL OUTPUTS ----\n";
        auto& o = ps.getOutputBlock(mx::HW::PIXEL_OUTPUTS);
        for (size_t i = 0; i < o.size(); ++i) dumpPort(o[i], "  O ");
        dumpGraph(&shader->getGraph(), 0);
        std::cout << "---- PIXEL SOURCE ----\n";
        std::cout << ps.getSourceCode() << "\n";
    } catch (const std::exception& e) {
        std::cout << "GEN EXCEPTION: " << e.what() << "\n";
        return 2;
    }
    return 0;
}
