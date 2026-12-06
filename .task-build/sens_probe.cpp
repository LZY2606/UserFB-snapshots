#include "task_support/fixture.h"
#include <MaterialXGenGlsl/Sensitivity.h>
#include <iostream>

static mx::DocumentPtr loadXml(const std::string& xml) {
    auto lib = mx::createDocument();
    mx::FileSearchPath paths; paths.append(mx::FilePath("."));
    mx::loadLibraries({"libraries"}, paths, lib);
    auto doc = mx::createDocument();
    mx::readFromXmlString(doc, xml);
    doc->setDataLibrary(lib);
    std::string why;
    if (!doc->validate(&why)) throw std::runtime_error("INVALID DOC: " + why);
    return doc;
}

int main() {
    try {
        auto doc = loadXml(R"(<materialx version="1.39">
  <nodedef name="ND_dual" node="dual">
    <input name="a" type="float" value="1.0"/>
    <input name="b" type="float" value="2.0"/>
    <output name="o1" type="float"/>
    <output name="o2" type="vector3"/>
  </nodedef>
  <implementation name="IM_dual_genglsl" nodedef="ND_dual" target="genglsl" nodegraph="dualGraph"/>
  <nodegraph name="dualGraph">
    <multiply name="dm" type="float">
      <input name="in1" type="float" interfacename="a"/>
      <input name="in2" type="float" value="2.0"/>
    </multiply>
    <combine3 name="dcb" type="vector3">
      <input name="in1" type="float" nodename="dm"/>
      <input name="in2" type="float" interfacename="b"/>
      <input name="in3" type="float" value="7.0"/>
    </combine3>
    <output name="o1" type="float" nodename="dm"/>
    <output name="o2" type="vector3" nodename="dcb"/>
  </nodegraph>
  <nodedef name="ND_outer" node="outer">
    <input name="oa" type="float" value="1.0"/>
    <input name="ob" type="float" value="2.0"/>
    <input name="oc" type="float" value="3.0"/>
    <output name="oroot" type="float"/>
  </nodedef>
  <implementation name="IM_outer_genglsl" nodedef="ND_outer" target="genglsl" nodegraph="outerGraph"/>
  <nodegraph name="outerGraph">
    <node name="q1" type="multioutput" nodedef="ND_dual">
      <input name="a" type="float" interfacename="oa"/>
      <input name="b" type="float" value="4.0"/>
    </node>
    <node name="q2" type="multioutput" nodedef="ND_dual">
      <input name="a" type="float" value="5.0"/>
      <input name="b" type="float" interfacename="oc"/>
    </node>
    <dotproduct name="d1" type="float">
      <input name="in1" type="vector3" nodename="q1" output="o2"/>
      <input name="in2" type="vector3" value="1.0, 1.0, 1.0"/>
    </dotproduct>
    <dotproduct name="d2" type="float">
      <input name="in1" type="vector3" nodename="q2" output="o2"/>
      <input name="in2" type="vector3" value="1.0, 1.0, 1.0"/>
    </dotproduct>
    <add name="s1" type="float">
      <input name="in1" type="float" nodename="q1" output="o1"/>
      <input name="in2" type="float" nodename="d1"/>
    </add>
    <add name="s2" type="float">
      <input name="in1" type="float" nodename="q2" output="o1"/>
      <input name="in2" type="float" nodename="d2"/>
    </add>
    <multiply name="ym" type="float">
      <input name="in1" type="float" interfacename="ob"/>
      <input name="in2" type="float" value="2.0"/>
    </multiply>
    <add name="t1" type="float">
      <input name="in1" type="float" nodename="s1"/>
      <input name="in2" type="float" nodename="s2"/>
    </add>
    <add name="or" type="float">
      <input name="in1" type="float" nodename="t1"/>
      <input name="in2" type="float" nodename="ym"/>
    </add>
    <output name="oroot" type="float" nodename="or"/>
  </nodegraph>
  <node name="o1" type="float" nodedef="ND_outer">
    <input name="oa" type="float" value="3.0"/>
    <input name="ob" type="float" value="6.0"/>
    <input name="oc" type="float" value="1.0"/>
  </node>
  <output name="root" type="float" nodename="o1"/>
</materialx>)");
        auto gen = mx::GlslShaderGenerator::create();
        mx::GenContext ctx(gen);
        sourcePaths(ctx);
        auto r = mx::GlslSensitivityGenerator::generate("nestprobe", doc->getOutput("root"),
            mx::StringVec{"o1/oa","o1/ob","o1/oc"}, ctx);
        std::cout << "META uniforms=";
        for (auto& u : r.parameterUniforms) std::cout << u << ",";
        std::cout << " defs=" << r.pullbackDefinitions << " calls=" << r.pullbackCalls << "\n";
        const auto& src = r.shader->getStage(mx::Stage::PIXEL).getSourceCode();
        auto b = src.find("@@MX_SENSITIVITY_BEGIN@@");
        auto e = src.find("@@MX_SENSITIVITY_END@@");
        std::cout << src.substr(b - 4, e - b + 30) << "\n";
        std::cout << "===== TAIL MAIN =====\n";
        std::cout << src.substr(src.rfind("void main()")) << "\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "EXC: " << ex.what() << "\n";
        return 1;
    }
}
