#include "task_support/fixture.h"
#include <MaterialXGenGlsl/GlslShaderGenerator.h>
#include <MaterialXGenShader/GenContext.h>
#include <MaterialXGenShader/Shader.h>
#include <MaterialXGenShader/ShaderGraph.h>
#include <MaterialXGenShader/ShaderNode.h>
#include <MaterialXGenShader/Nodes/CompoundNode.h>
#include <MaterialXGenHw/HwConstants.h>
#include <iostream>

static void dumpGraph(const mx::ShaderGraph& g, int indent) {
    std::string pad(indent*2, ' ');
    std::cout << pad << "GRAPH name='" << g.getName() << "' nodes=" << g.getNodes().size() << "\n";
    std::cout << pad << " graphInputSockets(" << g.numInputSockets() << "):\n";
    for (auto* s : g.getInputSockets()) {
        std::cout << pad << "  GIS name='" << s->getName() << "' var='" << s->getVariable()
                  << "' path='" << s->getPath() << "' type=" << s->getType().getName()
                  << " uniform=" << s->isUniform() << " conns=" << s->getConnections().size();
        if (s->getValue()) std::cout << " value='" << s->getValue()->getValueString() << "'";
        std::cout << "\n";
    }
    std::cout << pad << " graphOutputSockets(" << g.numOutputSockets() << "):\n";
    for (auto* s : g.getOutputSockets()) {
        std::cout << pad << "  GOS name='" << s->getName() << "' var='" << s->getVariable()
                  << "' path='" << s->getPath() << "' type=" << s->getType().getName()
                  << " conn=" << (s->getConnection() ? s->getConnection()->getFullName() : std::string("none")) << "\n";
    }
    for (const mx::ShaderNode* n : g.getNodes()) {
        std::cout << pad << " NODE name='" << n->getName() << "' uid='" << n->getUniqueId()
                  << "' impl='" << n->getImplementation().getName() << "' class=0x" << std::hex
                  << n->getClassification() << std::dec << "\n";
        for (auto* in : n->getInputs()) {
            std::cout << pad << "   IN  name='" << in->getName() << "' var='" << in->getVariable()
                      << "' path='" << in->getPath() << "' type=" << in->getType().getName()
                      << " uniform=" << in->isUniform()
                      << " conn=" << (in->getConnection() ? in->getConnection()->getFullName() : std::string("none"));
            if (in->getValue()) std::cout << " value='" << in->getValue()->getValueString() << "'";
            std::cout << "\n";
        }
        for (auto* out : n->getOutputs()) {
            std::cout << pad << "   OUT name='" << out->getName() << "' var='" << out->getVariable()
                      << "' path='" << out->getPath() << "' type=" << out->getType().getName()
                      << " downConns=" << out->getConnections().size() << "\n";
        }
        if (auto* cn = dynamic_cast<const mx::CompoundNode*>(&n->getImplementation())) {
            if (auto* ig = cn->getGraph()) dumpGraph(*ig, indent+2);
        }
    }
}

static void dumpShader(mx::ShaderPtr s) {
    dumpGraph(s->getGraph(), 0);
    auto& ps = s->getStage(mx::Stage::PIXEL);
    std::cout << "PUBLIC UNIFORMS:\n";
    auto& ub = ps.getUniformBlock(mx::HW::PUBLIC_UNIFORMS);
    for (size_t i=0;i<ub.size();++i)
        std::cout << "  U var='" << ub[i]->getVariable() << "' name='" << ub[i]->getName()
                  << "' type=" << ub[i]->getType().getName()
                  << " value=" << (ub[i]->getValue()?ub[i]->getValue()->getValueString():std::string("null")) << "\n";
    std::cout << "PIXEL OUTPUTS:\n";
    auto& ob = ps.getOutputBlock(mx::HW::PIXEL_OUTPUTS);
    for (size_t i=0;i<ob.size();++i)
        std::cout << "  O var='" << ob[i]->getVariable() << "' type=" << ob[i]->getType().getName() << "\n";
}

int main() {
    try {
        std::cout << "########## SIMPLE FIXTURE ##########\n";
        {
            auto doc = fixture();
            auto gen = mx::GlslShaderGenerator::create();
            mx::GenContext c(gen);
            sourcePaths(c);
            auto s = gen->generate("numeric", doc->getOutput("root"), c);
            dumpShader(s);
        }
        std::cout << "########## COMPOUND DOC ##########\n";
        {
            auto lib = mx::createDocument();
            mx::FileSearchPath paths; paths.append(mx::FilePath("."));
            mx::loadLibraries({"libraries"}, paths, lib);
            auto d = mx::createDocument();
            mx::readFromXmlString(d, R"(<materialx version="1.39">
  <nodedef name="ND_pair" node="pair">
    <input name="a" type="float" value="1.0"/>
    <input name="b" type="float" value="2.0"/>
    <output name="o1" type="float"/>
    <output name="o2" type="vector3"/>
  </nodedef>
  <implementation name="IM_pair_genglsl" nodedef="ND_pair" target="genglsl" nodegraph="pairGraph"/>
  <nodegraph name="pairGraph">
    <multiply name="px" type="float">
      <input name="in1" type="float" interfacename="a"/>
      <input name="in2" type="float" value="3.0"/>
    </multiply>
    <combine3 name="cb" type="vector3">
      <input name="in1" type="float" nodename="px"/>
      <input name="in2" type="float" value="4.0"/>
      <input name="in3" type="float" value="5.0"/>
    </combine3>
    <output name="o1" type="float" nodename="px"/>
    <output name="o2" type="vector3" nodename="cb"/>
  </nodegraph>
  <node name="c1" type="multioutput" nodedef="ND_pair">
    <input name="a" type="float" value="7.0"/>
    <input name="b" type="float" value="8.0"/>
  </node>
  <node name="c2" type="multioutput" nodedef="ND_pair">
    <input name="a" type="float" value="9.0"/>
    <input name="b" type="float" value="10.0"/>
  </node>
  <dotproduct name="dp" type="float">
    <input name="in1" type="vector3" nodename="c1" output="o2"/>
    <input name="in2" type="vector3" value="1.0, 2.0, 3.0"/>
  </dotproduct>
  <multiply name="rootm" type="float">
    <input name="in1" type="float" nodename="c1" output="o1"/>
    <input name="in2" type="float" nodename="dp"/>
  </multiply>
  <add name="tail" type="float">
    <input name="in1" type="float" nodename="c2" output="o1"/>
    <input name="in2" type="float" nodename="rootm"/>
  </add>
  <output name="root" type="float" nodename="tail"/>
</materialx>)");
            d->setDataLibrary(lib);
            std::string why;
            if (!d->validate(&why)) { std::cerr << "INVALID: " << why << "\n"; return 1; }
            auto gen = mx::GlslShaderGenerator::create();
            mx::GenContext c(gen);
            sourcePaths(c);
            auto s = gen->generate("probe", d->getOutput("root"), c);
            dumpShader(s);
            std::cout << "===== COMPOUND SOURCE =====\n" << s->getStage(mx::Stage::PIXEL).getSourceCode() << "\n";
        }
        return 0;
    } catch (const std::exception& e) { std::cerr << "EXC: " << e.what() << "\n"; return 2; }
}
