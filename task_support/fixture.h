#pragma once
#include <MaterialXCore/Document.h>
#include <MaterialXFormat/Util.h>
#include <MaterialXFormat/XmlIo.h>
#include <MaterialXGenGlsl/GlslShaderGenerator.h>
#include <MaterialXGenShader/GenContext.h>
#include <MaterialXGenShader/Shader.h>
#include <MaterialXGenShader/ShaderGraph.h>
#include <MaterialXGenHw/HwConstants.h>
namespace mx = MaterialX;
inline mx::DocumentPtr fixture(){ auto lib=mx::createDocument();mx::FileSearchPath paths;paths.append(mx::FilePath("."));mx::loadLibraries({"libraries"},paths,lib);auto doc=mx::createDocument();mx::readFromXmlString(doc,R"(<materialx version="1.39"><multiply name="m" type="float"><input name="in1" type="float" value="0.5"/><input name="in2" type="float" value="2.0"/></multiply><output name="root" type="float" nodename="m"/></materialx>)");doc->setDataLibrary(lib);return doc;}
inline void sourcePaths(mx::GenContext& c){mx::FileSearchPath p;p.append(mx::FilePath("libraries"));c.registerSourceCodeSearchPath(p);}
