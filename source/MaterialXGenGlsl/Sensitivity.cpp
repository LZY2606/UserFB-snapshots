//
// Copyright Contributors to the MaterialX Project
// SPDX-License-Identifier: Apache-2.0
//

#include <MaterialXGenGlsl/Sensitivity.h>

#include <MaterialXGenGlsl/GlslShaderGenerator.h>

#include <MaterialXGenHw/HwConstants.h>

#include <MaterialXGenShader/Exception.h>
#include <MaterialXGenShader/ShaderGraph.h>
#include <MaterialXGenShader/ShaderNode.h>
#include <MaterialXGenShader/ShaderStage.h>
#include <MaterialXGenShader/Nodes/CompoundNode.h>

#include <MaterialXCore/Definition.h>
#include <MaterialXCore/Document.h>
#include <MaterialXCore/Node.h>
#include <MaterialXCore/Traversal.h>
#include <MaterialXCore/Value.h>

#include <algorithm>
#include <functional>
#include <iomanip>
#include <map>
#include <set>
#include <sstream>
#include <unordered_map>
#include <unordered_set>
#include <vector>

MATERIALX_NAMESPACE_BEGIN

namespace
{

// ---------------------------------------------------------------------------
// Small helpers
// ---------------------------------------------------------------------------

[[noreturn]] void sensError(const string& path, const string& message)
{
    throw ExceptionShaderGenError(
        "GlslSensitivityGenerator" + (path.empty() ? string() : (" at '" + path + "'")) +
        ": " + message);
}

string formatFloat(double value)
{
    std::ostringstream os;
    os << std::setprecision(17) << value;
    string result = os.str();
    if (result.find('.') == string::npos &&
        result.find('e') == string::npos &&
        result.find('E') == string::npos)
    {
        result += ".0";
    }
    return result;
}

string glslTypeName(TypeDesc type)
{
    if (type == Type::VECTOR3)
    {
        return "vec3";
    }
    if (type == Type::VECTOR4)
    {
        return "vec4";
    }
    if (type == Type::INTEGER)
    {
        return "int";
    }
    return "float";
}

string zeroLiteral(TypeDesc type)
{
    if (type == Type::VECTOR3)
    {
        return "vec3(0.0, 0.0, 0.0)";
    }
    if (type == Type::VECTOR4)
    {
        return "vec4(0.0, 0.0, 0.0, 0.0)";
    }
    if (type == Type::INTEGER)
    {
        return "0";
    }
    return "0.0";
}

string valueLiteral(const ShaderPort* port)
{
    ValuePtr value = port->getValue();
    if (value)
    {
        if (port->getType() == Type::VECTOR3)
        {
            const Vector3& v = value->asA<Vector3>();
            return "vec3(" + formatFloat(static_cast<double>(v[0])) + ", " +
                   formatFloat(static_cast<double>(v[1])) + ", " +
                   formatFloat(static_cast<double>(v[2])) + ")";
        }
        if (port->getType() == Type::FLOAT)
        {
            return formatFloat(static_cast<double>(value->asA<float>()));
        }
    }
    if (port->getType() == Type::VECTOR3)
    {
        return zeroLiteral(Type::VECTOR3);
    }
    return "0.0";
}

string joinStrings(const StringVec& parts, const string& separator)
{
    std::ostringstream os;
    for (size_t i = 0; i < parts.size(); ++i)
    {
        if (i)
        {
            os << separator;
        }
        os << parts[i];
    }
    return os.str();
}

StringVec splitPath(const string& path)
{
    StringVec result;
    std::stringstream ss(path);
    string segment;
    while (std::getline(ss, segment, '/'))
    {
        result.push_back(segment);
    }
    return result;
}

/// The finite set of node operations supported by the sensitivity backend,
/// keyed by the resolved nodedef name so that operation/type combinations
/// follow the standard nodedef definitions.
enum class SensOp
{
    Unknown,
    Constant,
    Add,
    Subtract,
    Multiply,
    Divide,
    Sin,
    Cos,
    Mix,
    DotProduct,
    Normalize,
    Combine3,
    Extract,
    IfGreater,
    Compound
};

SensOp opFromNodeDef(const string& nodeDefName)
{
    static const std::map<string, SensOp> table = {
        {"ND_constant_float", SensOp::Constant},
        {"ND_constant_vector3", SensOp::Constant},

        {"ND_add_float", SensOp::Add},
        {"ND_add_vector3", SensOp::Add},
        {"ND_add_vector3FA", SensOp::Add},

        {"ND_subtract_float", SensOp::Subtract},
        {"ND_subtract_vector3", SensOp::Subtract},
        {"ND_subtract_vector3FA", SensOp::Subtract},

        {"ND_multiply_float", SensOp::Multiply},
        {"ND_multiply_vector3", SensOp::Multiply},
        {"ND_multiply_vector3FA", SensOp::Multiply},

        {"ND_divide_float", SensOp::Divide},
        {"ND_divide_vector3", SensOp::Divide},
        {"ND_divide_vector3FA", SensOp::Divide},

        {"ND_sin_float", SensOp::Sin},
        {"ND_sin_vector3", SensOp::Sin},
        {"ND_cos_float", SensOp::Cos},
        {"ND_cos_vector3", SensOp::Cos},

        {"ND_mix_float", SensOp::Mix},
        {"ND_mix_vector3", SensOp::Mix},

        {"ND_dotproduct_vector3", SensOp::DotProduct},
        {"ND_normalize_vector3", SensOp::Normalize},
        {"ND_combine3_vector3", SensOp::Combine3},
        {"ND_extract_vector3", SensOp::Extract},

        {"ND_ifgreater_float", SensOp::IfGreater},
        {"ND_ifgreater_vector3", SensOp::IfGreater}
    };
    auto it = table.find(nodeDefName);
    return it == table.end() ? SensOp::Unknown : it->second;
}

/// Classify a node in the resolved ShaderGraph. Compound implementations are
/// recognized through the production CompoundNode; every other node is
/// classified via its resolved document nodedef (the same resolution chain
/// used by ordinary generation).
SensOp classifyShaderNode(const ShaderNode& node, ConstDocumentPtr document, string& nodeDefName)
{
    if (dynamic_cast<const CompoundNode*>(&node.getImplementation()) != nullptr)
    {
        nodeDefName = node.getImplementation().getName();
        return SensOp::Compound;
    }

    nodeDefName.clear();
    ElementPtr element = document ? document->getDescendant(node.getUniqueId()) : nullptr;
    if (element)
    {
        NodePtr documentNode = element->asA<Node>();
        if (documentNode)
        {
            NodeDefPtr nodeDef = documentNode->getNodeDef();
            if (nodeDef)
            {
                nodeDefName = nodeDef->getName();
                SensOp op = opFromNodeDef(nodeDefName);
                if (op != SensOp::Unknown)
                {
                    return op;
                }
            }
        }
    }

    // Fall back to the resolved implementation element name, e.g.
    // "IM_add_float_genglsl".
    const string& implName = node.getImplementation().getName();
    static const std::map<string, SensOp> implTable = {
        {"IM_constant_float_genglsl", SensOp::Constant},
        {"IM_constant_vector3_genglsl", SensOp::Constant},
        {"IM_add_float_genglsl", SensOp::Add},
        {"IM_add_vector3_genglsl", SensOp::Add},
        {"IM_add_vector3FA_genglsl", SensOp::Add},
        {"IM_subtract_float_genglsl", SensOp::Subtract},
        {"IM_subtract_vector3_genglsl", SensOp::Subtract},
        {"IM_subtract_vector3FA_genglsl", SensOp::Subtract},
        {"IM_multiply_float_genglsl", SensOp::Multiply},
        {"IM_multiply_vector3_genglsl", SensOp::Multiply},
        {"IM_multiply_vector3FA_genglsl", SensOp::Multiply},
        {"IM_divide_float_genglsl", SensOp::Divide},
        {"IM_divide_vector3_genglsl", SensOp::Divide},
        {"IM_divide_vector3FA_genglsl", SensOp::Divide},
        {"IM_sin_float_genglsl", SensOp::Sin},
        {"IM_sin_vector3_genglsl", SensOp::Sin},
        {"IM_cos_float_genglsl", SensOp::Cos},
        {"IM_cos_vector3_genglsl", SensOp::Cos},
        {"IM_mix_float_genglsl", SensOp::Mix},
        {"IM_mix_vector3_genglsl", SensOp::Mix},
        {"IM_dotproduct_vector3_genglsl", SensOp::DotProduct},
        {"IM_normalize_vector3_genglsl", SensOp::Normalize},
        {"IM_combine3_vector3_genglsl", SensOp::Combine3},
        {"IM_extract_vector3_genglsl", SensOp::Extract},
        {"IM_ifgreater_float_genglsl", SensOp::IfGreater},
        {"IM_ifgreater_vector3_genglsl", SensOp::IfGreater}
    };
    auto it = implTable.find(implName);
    return it == implTable.end() ? SensOp::Unknown : it->second;
}

// ---------------------------------------------------------------------------
// Document level validation (before touching the generation chain, so a
// rejected request leaves the context untouched).
// ---------------------------------------------------------------------------

std::set<string> collectReachableTopLevelNodes(OutputPtr root)
{
    std::set<string> reachable;
    for (const Edge& edge : root->traverseGraph())
    {
        ElementPtr upstream = edge.getUpstreamElement();
        if (!upstream)
        {
            continue;
        }
        if (upstream->isA<Output>())
        {
            NodePtr connected = upstream->asA<Output>()->getConnectedNode();
            if (connected)
            {
                upstream = connected;
            }
            else
            {
                continue;
            }
        }
        NodePtr node = upstream->asA<Node>();
        if (node && node->getParent() && node->getParent()->isA<Document>())
        {
            reachable.insert(node->getName());
        }
    }
    return reachable;
}

struct ValidatedParameter
{
    string path;
    string uniformName;
    ShaderOutput* socket = nullptr;
};

vector<ValidatedParameter> validateParameterPaths(DocumentPtr document, OutputPtr root,
                                                 const StringVec& parameterPaths)
{
    if (parameterPaths.size() < 1 || parameterPaths.size() > 3)
    {
        sensError(root ? root->getNamePath() : string(),
                  "Sensitivity generation requires between 1 and 3 parameter paths, got " +
                      std::to_string(parameterPaths.size()));
    }

    std::set<string> seenPaths;
    std::set<string> reachable = collectReachableTopLevelNodes(root);
    vector<ValidatedParameter> result;

    for (const string& path : parameterPaths)
    {
        if (path.empty())
        {
            sensError("", "Parameter paths must not be empty");
        }
        if (!seenPaths.insert(path).second)
        {
            sensError(path, "Duplicate parameter path; parameter paths must be distinct");
        }

        StringVec segments = splitPath(path);
        if (segments.size() != 2 || segments[0].empty() || segments[1].empty())
        {
            sensError(path, "Parameter path must be a document-rooted 'node/input' path");
        }

        ElementPtr element = document->getDescendant(path);
        if (!element)
        {
            sensError(path, "Parameter path does not resolve to a document element");
        }
        InputPtr input = element->asA<Input>();
        if (!input)
        {
            sensError(path, "Path does not name an input port (resolved element category '" +
                                element->getCategory() + "')");
        }

        NodePtr node = input->getParent() ? input->getParent()->asA<Node>() : nullptr;
        if (!node || node->getParent() != document)
        {
            sensError(path,
                      "Only unconnected float inputs of top-level document nodes can be "
                      "sensitivity parameters");
        }
        if (input->getType() != "float")
        {
            sensError(path, "Only float inputs can be sensitivity parameters (input type '" +
                                input->getType() + "')");
        }
        if (!input->getNodeName().empty() || input->getConnectedNode())
        {
            sensError(path, "Parameter input is connected; only unconnected inputs expose an "
                            "independent uniform");
        }
        if (!reachable.count(node->getName()))
        {
            sensError(path, "Parameter node is not reachable from root output '" + root->getName() + "'");
        }

        result.push_back({path, "", nullptr});
    }
    return result;
}

/// Detect recursive compound (nodegraph) implementations at document level.
/// The production CompoundNode builder would recurse indefinitely on a cycle,
/// so such requests are rejected with a path-bearing error before generation.
void detectRecursiveCompounds(DocumentPtr document, OutputPtr root, const string& target)
{
    std::set<NodeGraph*> visited;
    std::set<NodeGraph*> active;

    std::function<void(NodeGraph*, const string&)> walkGraph =
        [&](NodeGraph* graph, const string& referencedFromPath)
    {
        if (!graph || visited.count(graph))
        {
            return;
        }
        if (active.count(graph))
        {
            sensError(referencedFromPath,
                      "Recursive compound implementation: nodegraph '" + graph->getName() +
                          "' (or one of its compounds) references itself");
        }
        active.insert(graph);

        for (NodePtr node : graph->getNodes())
        {
            NodeDefPtr nodeDef = node->getNodeDef();
            if (!nodeDef)
            {
                continue;
            }
            InterfaceElementPtr implementation = nodeDef->getImplementation(target, true);
            NodeGraphPtr childGraph = implementation ? implementation->asA<NodeGraph>() : nullptr;
            if (childGraph)
            {
                walkGraph(childGraph.get(), node->getNamePath());
            }
        }

        active.erase(graph);
        visited.insert(graph);
    };

    std::set<string> reachable = collectReachableTopLevelNodes(root);
    for (const string& nodeName : reachable)
    {
        NodePtr node = document->getNode(nodeName);
        if (!node)
        {
            continue;
        }
        NodeDefPtr nodeDef = node->getNodeDef();
        if (!nodeDef)
        {
            continue;
        }
        InterfaceElementPtr implementation = nodeDef->getImplementation(target, true);
        NodeGraphPtr graph = implementation ? implementation->asA<NodeGraph>() : nullptr;
        if (graph)
        {
            walkGraph(graph.get(), node->getNamePath());
        }
    }
}

// ---------------------------------------------------------------------------
// GLSL emission model
// ---------------------------------------------------------------------------

struct Slot
{
    TypeDesc type;
    string primal;  ///< GLSL expression evaluating the primal value.
    string adjoint; ///< GLSL lvalue accumulating the adjoint.
};

struct CompoundRecord
{
    ShaderGraph* graph = nullptr;
    int id = -1;
    string forwardName;
    string pullbackName;
};

class CodeWriter
{
  public:
    void line(int indent, const string& text)
    {
        _code.append(static_cast<size_t>(std::max(0, indent) * 4), ' ');
        _code += text;
        _code += '\n';
    }

    const string& str() const { return _code; }

  private:
    string _code;
};

struct EmitScope
{
    ShaderGraph* graph = nullptr;
    std::unordered_map<const ShaderOutput*, Slot> slots;
    int callSequence = 0;
};

class SensitivityBuilder
{
  public:
    SensitivityBuilder(ShaderGraph& root, DocumentPtr document,
                      const vector<ValidatedParameter>& parameters)
        : _root(root),
          _document(document),
          _parameters(parameters)
    {
        for (size_t i = 0; i < _parameters.size(); ++i)
        {
            _parameterIndexByUniform[_parameters[i].uniformName] = static_cast<int>(i);
        }
        discoverCompounds(&_root);
    }

    size_t pullbackDefinitions() const { return _compounds.size(); }
    size_t pullbackCalls() const { return _pullbackCalls; }

    string build()
    {
        CodeWriter code;
        emitHeaderAndUniforms(code);

        // Emit compound functions dependency-first (children before parents).
        for (int id : emissionOrder())
        {
            emitCompoundForward(code, _compounds[id]);
            emitCompoundPullback(code, _compounds[id]);
        }

        emitSensitivityEntry(code);
        emitMain(code);
        return code.str();
    }

  private:
    ShaderGraph& _root;
    DocumentPtr _document;
    vector<ValidatedParameter> _parameters;

    vector<CompoundRecord> _compounds;
    std::unordered_map<const ShaderGraph*, int> _compoundId;
    std::unordered_map<string, int> _parameterIndexByUniform;
    size_t _pullbackCalls = 0;

    // -- compound discovery -------------------------------------------------

    void discoverCompounds(ShaderGraph* graph)
    {
        for (ShaderNode* node : graph->getNodes())
        {
            const CompoundNode* compound =
                dynamic_cast<const CompoundNode*>(&node->getImplementation());
            if (!compound)
            {
                continue;
            }
            ShaderGraph* childGraph = compound->getGraph();
            if (!childGraph)
            {
                sensError(node->getUniqueId(), "Compound implementation has no shader graph");
            }
            if (_compoundId.find(childGraph) != _compoundId.end())
            {
                continue;
            }

            CompoundRecord record;
            record.graph = childGraph;
            record.id = static_cast<int>(_compounds.size());
            record.forwardName = "mx_fwd_c" + std::to_string(record.id);
            record.pullbackName = "mx_pull_c" + std::to_string(record.id);
            _compoundId[childGraph] = record.id;
            _compounds.push_back(record);

            discoverCompounds(childGraph);
        }
    }

    /// Topological order of compound records so called functions are emitted
    /// before their callers. The compound graph DAG was cycle-checked at
    /// document level.
    vector<int> emissionOrder() const
    {
        vector<vector<int>> dependencies(_compounds.size());
        for (const CompoundRecord& record : _compounds)
        {
            for (ShaderNode* node : record.graph->getNodes())
            {
                const CompoundNode* compound =
                    dynamic_cast<const CompoundNode*>(&node->getImplementation());
                if (!compound)
                {
                    continue;
                }
                ShaderGraph* childGraph = compound->getGraph();
                auto it = _compoundId.find(childGraph);
                if (it != _compoundId.end() && it->second != record.id)
                {
                    dependencies[record.id].push_back(it->second);
                }
            }
        }

        vector<int> order;
        std::set<int> emitted;
        bool progress = true;
        while (order.size() < _compounds.size() && progress)
        {
            progress = false;
            for (int id = 0; id < static_cast<int>(_compounds.size()); ++id)
            {
                if (emitted.count(id))
                {
                    continue;
                }
                bool ready = true;
                for (int dep : dependencies[id])
                {
                    if (!emitted.count(dep))
                    {
                        ready = false;
                        break;
                    }
                }
                if (ready)
                {
                    emitted.insert(id);
                    order.push_back(id);
                    progress = true;
                }
            }
        }
        if (order.size() != _compounds.size())
        {
            sensError("", "Internal error: cyclic compound implementation graph");
        }
        return order;
    }

    // -- shared scope setup -------------------------------------------------

    void registerNodeOutputSlots(EmitScope& scope, ShaderGraph& graph)
    {
        const vector<ShaderNode*>& nodes = graph.getNodes();
        for (size_t ni = 0; ni < nodes.size(); ++ni)
        {
            ShaderNode* node = nodes[ni];
            for (size_t oi = 0; oi < node->numOutputs(); ++oi)
            {
                ShaderOutput* output = node->getOutput(oi);
                Slot slot;
                slot.type = output->getType();
                slot.primal = "p" + std::to_string(ni) + "_" + std::to_string(oi);
                slot.adjoint = "a" + std::to_string(ni) + "_" + std::to_string(oi);
                scope.slots[output] = slot;
            }
        }
    }

    Slot sourceSlot(EmitScope& scope, const ShaderInput* input, const string& where)
    {
        const ShaderOutput* source = input->getConnection();
        if (source)
        {
            auto it = scope.slots.find(source);
            if (it == scope.slots.end())
            {
                sensError(where, "Internal error: unresolved upstream value '" + source->getVariable() + "'");
            }
            return it->second;
        }

        // Compound graphs are built with the reduced shader interface, so
        // literal-valued internal inputs stay unconnected and carry their
        // authored constant. Fold the literal as a primal expression; such a
        // constant leaf has no adjoint accumulator (adjoint stays empty).
        if (input->getValue())
        {
            Slot constant;
            constant.type = input->getType();
            constant.primal = valueLiteral(input);
            constant.adjoint.clear();
            return constant;
        }
        sensError(where, "Input has neither an upstream connection nor a constant value");
    }

    void addAccumulation(CodeWriter& code, int indent, const Slot destination, const string& rhs)
    {
        if (destination.adjoint.empty())
        {
            return; // Constant leaf: nothing to accumulate an adjoint into.
        }
        code.line(indent, destination.adjoint + " = " + destination.adjoint + " + (" + rhs + ");");
    }

    static string negateExpr(const string& expression)
    {
        return "(0.0 - (" + expression + "))";
    }

    static string reduceVector3(const string& vectorExpression)
    {
        return "((" + vectorExpression + ")[0] + (" + vectorExpression + ")[1] + (" +
               vectorExpression + ")[2])";
    }

    // -- header / uniforms --------------------------------------------------

    void emitHeaderAndUniforms(CodeWriter& code)
    {
        code.line(0, "#version 400");
        code.line(0, "//");
        code.line(0, "// Sensitivity shader generated by MaterialXGenGlsl::GlslSensitivityGenerator");
        code.line(0, "// Pixel color: vec4(root_value, gradient_parameter_0, gradient_parameter_1, gradient_parameter_2)");
        code.line(0, "// Analytic reverse-mode adjoints over the resolved MaterialX ShaderGraph.");
        code.line(0, "");

        // Declare the real published public uniforms for every live root
        // interface socket. Parameter sockets are also declared here because
        // main binds them to the mx_sensitivity value arguments.
        for (ShaderGraphInputSocket* socket : _root.getInputSockets())
        {
            if (socket->getConnections().empty())
            {
                continue;
            }
            if (socket->getType() != Type::FLOAT && socket->getType() != Type::VECTOR3)
            {
                // Integer sockets are only the constant extract index, which
                // is folded as a literal by the extract rule.
                continue;
            }
            code.line(0, "uniform " + glslTypeName(socket->getType()) + " " +
                             socket->getVariable() + " = " + valueLiteral(socket) + ";");
        }
        code.line(0, "");
        code.line(0, "out vec4 root;");
        code.line(0, "");
    }

    // -- forward emission ---------------------------------------------------

    void emitForwardGraph(CodeWriter& code, int indent, EmitScope& scope, ShaderGraph& graph)
    {
        const vector<ShaderNode*>& nodes = graph.getNodes();
        for (size_t ni = 0; ni < nodes.size(); ++ni)
        {
            ShaderNode* node = nodes[ni];
            string nodeDefName;
            SensOp op = classifyShaderNode(*node, _document, nodeDefName);
            string where = node->getUniqueId();
            ShaderOutput* output0 = node->getOutput(0);
            const string& primal0 = scope.slots[output0].primal;

            switch (op)
            {
                case SensOp::Compound:
                    emitCompoundForwardCall(code, indent, scope, node, ni, where);
                    break;

                case SensOp::Constant:
                {
                    ShaderInput* valueInput = node->getInput("value");
                    Slot valueSlot = sourceSlot(scope, valueInput, where + "/value");
                    code.line(indent, glslTypeName(output0->getType()) + " " + primal0 + " = " +
                                          valueSlot.primal + ";");
                    break;
                }

                case SensOp::Add:
                case SensOp::Subtract:
                case SensOp::Multiply:
                case SensOp::Divide:
                    emitBinaryArithmeticForward(code, indent, scope, node, ni, op, where);
                    break;

                case SensOp::Sin:
                case SensOp::Cos:
                {
                    ShaderInput* input = node->getInput("in");
                    Slot inputSlot = sourceSlot(scope, input, where + "/in");
                    string function = op == SensOp::Sin ? "sin" : "cos";
                    code.line(indent, glslTypeName(output0->getType()) + " " + primal0 + " = " +
                                          function + "(" + inputSlot.primal + ");");
                    break;
                }

                case SensOp::Mix:
                {
                    ShaderInput* fg = node->getInput("fg");
                    ShaderInput* bg = node->getInput("bg");
                    ShaderInput* mix = node->getInput("mix");
                    Slot fgSlot = sourceSlot(scope, fg, where + "/fg");
                    Slot bgSlot = sourceSlot(scope, bg, where + "/bg");
                    Slot mixSlot = sourceSlot(scope, mix, where + "/mix");
                    if (mixSlot.type != Type::FLOAT)
                    {
                        sensError(where + "/mix", "mix factor must be float");
                    }
                    code.line(indent, glslTypeName(output0->getType()) + " " + primal0 + " = mix(" +
                                          bgSlot.primal + ", " + fgSlot.primal + ", " + mixSlot.primal + ");");
                    break;
                }

                case SensOp::DotProduct:
                {
                    ShaderInput* in1 = node->getInput("in1");
                    ShaderInput* in2 = node->getInput("in2");
                    Slot s1 = sourceSlot(scope, in1, where + "/in1");
                    Slot s2 = sourceSlot(scope, in2, where + "/in2");
                    if (s1.type != Type::VECTOR3 || s2.type != Type::VECTOR3)
                    {
                        sensError(where, "dotproduct requires vector3 inputs");
                    }
                    code.line(indent, "float " + primal0 + " = dot(" + s1.primal + ", " + s2.primal + ");");
                    break;
                }

                case SensOp::Normalize:
                {
                    ShaderInput* input = node->getInput("in");
                    Slot inputSlot = sourceSlot(scope, input, where + "/in");
                    if (inputSlot.type != Type::VECTOR3)
                    {
                        sensError(where + "/in", "normalize requires a vector3 input");
                    }
                    code.line(indent, "vec3 " + primal0 + " = normalize(" + inputSlot.primal + ");");
                    break;
                }

                case SensOp::Combine3:
                {
                    ShaderInput* in1 = node->getInput("in1");
                    ShaderInput* in2 = node->getInput("in2");
                    ShaderInput* in3 = node->getInput("in3");
                    Slot s1 = sourceSlot(scope, in1, where + "/in1");
                    Slot s2 = sourceSlot(scope, in2, where + "/in2");
                    Slot s3 = sourceSlot(scope, in3, where + "/in3");
                    code.line(indent, "vec3 " + primal0 + " = vec3(" + s1.primal + ", " + s2.primal +
                                          ", " + s3.primal + ");");
                    break;
                }

                case SensOp::Extract:
                {
                    ShaderInput* input = node->getInput("in");
                    ShaderInput* indexInput = node->getInput("index");
                    Slot inputSlot = sourceSlot(scope, input, where + "/in");
                    if (inputSlot.type != Type::VECTOR3)
                    {
                        sensError(where + "/in", "extract requires a vector3 input");
                    }
                    int index = constantExtractIndex(indexInput, where);
                    code.line(indent, "float " + primal0 + " = (" + inputSlot.primal + ")[" +
                                          std::to_string(index) + "];");
                    break;
                }

                case SensOp::IfGreater:
                    emitIfGreaterForward(code, indent, scope, node, primal0, where);
                    break;

                case SensOp::Unknown:
                default:
                    sensError(where, "Unsupported node or type combination ('" + nodeDefName +
                                         "'); sensitivity supports only the documented float/vector3 "
                                         "math, channel and conditional nodes");
            }
        }
    }

    int constantExtractIndex(const ShaderInput* indexInput, const string& where)
    {
        if (!indexInput)
        {
            sensError(where, "extract node is missing its constant index input");
        }
        ValuePtr value = indexInput->getValue();
        int index = -1;
        if (value)
        {
            try
            {
                index = std::stoi(value->getValueString());
            }
            catch (...)
            {
                index = -1;
            }
        }
        if (index < 0 || index > 2)
        {
            sensError(where + "/index",
                      "extract index must be a constant integer in [0,2], got '" +
                          (value ? value->getValueString() : string()) + "'");
        }
        return index;
    }

    void emitBinaryArithmeticForward(CodeWriter& code, int indent, EmitScope& scope,
                                     ShaderNode* node, size_t ni, SensOp op, const string& where)
    {
        ShaderInput* in1 = node->getInput("in1");
        ShaderInput* in2 = node->getInput("in2");
        Slot s1 = sourceSlot(scope, in1, where + "/in1");
        Slot s2 = sourceSlot(scope, in2, where + "/in2");

        string symbol;
        switch (op)
        {
            case SensOp::Add: symbol = "+"; break;
            case SensOp::Subtract: symbol = "-"; break;
            case SensOp::Multiply: symbol = "*"; break;
            case SensOp::Divide: symbol = "/"; break;
            default: sensError(where, "Internal error: not a binary arithmetic op");
        }

        const string& primal0 = scope.slots[node->getOutput(0)].primal;
        bool scalar = (s1.type == Type::FLOAT && s2.type == Type::FLOAT);
        bool vector = (s1.type == Type::VECTOR3 && s2.type == Type::VECTOR3);
        bool broadcast = (s1.type == Type::VECTOR3 && s2.type == Type::FLOAT);
        if (!scalar && !vector && !broadcast)
        {
            sensError(where, "Unsupported type combination for arithmetic node ('" +
                                 s1.type.getName() + "', '" + s2.type.getName() + "'); expected "
                                 "float/float, vector3/vector3 or vector3/float broadcast");
        }
        code.line(indent, glslTypeName(node->getOutput(0)->getType()) + " " + primal0 + " = (" +
                              s1.primal + " " + symbol + " " + s2.primal + ");");
        (void)ni;
    }

    void emitIfGreaterForward(CodeWriter& code, int indent, EmitScope& scope,
                              ShaderNode* node, const string& primal0, const string& where)
    {
        ShaderInput* value1 = node->getInput("value1");
        ShaderInput* value2 = node->getInput("value2");
        ShaderInput* in1 = node->getInput("in1");
        ShaderInput* in2 = node->getInput("in2");
        Slot c1 = sourceSlot(scope, value1, where + "/value1");
        Slot c2 = sourceSlot(scope, value2, where + "/value2");
        Slot a = sourceSlot(scope, in1, where + "/in1");
        Slot b = sourceSlot(scope, in2, where + "/in2");
        if (c1.type != Type::FLOAT || c2.type != Type::FLOAT)
        {
            sensError(where, "ifgreater comparison inputs value1/value2 must be float");
        }
        if (a.type != Type::FLOAT && a.type != Type::VECTOR3)
        {
            sensError(where + "/in1", "ifgreater selected value must be float or vector3");
        }
        if (a.type != b.type)
        {
            sensError(where, "ifgreater selected inputs in1/in2 must share a type");
        }

        TypeDesc outType = node->getOutput(0)->getType();
        code.line(indent, glslTypeName(outType) + " " + primal0 + " = " + zeroLiteral(outType) + ";");
        code.line(indent, "if (" + c1.primal + " > " + c2.primal + ") {");
        code.line(indent + 1, primal0 + " = " + a.primal + ";");
        code.line(indent, "} else {");
        code.line(indent + 1, primal0 + " = " + b.primal + ";");
        code.line(indent, "}");
    }

    void emitCompoundForwardCall(CodeWriter& code, int indent, EmitScope& scope,
                                 ShaderNode* node, size_t ni, const string& where)
    {
        const CompoundNode* compound =
            dynamic_cast<const CompoundNode*>(&node->getImplementation());
        ShaderGraph* childGraph = compound->getGraph();
        auto idIt = _compoundId.find(childGraph);
        if (idIt == _compoundId.end())
        {
            sensError(where, "Compound implementation was not registered for pullback generation");
        }
        int id = idIt->second;
        const CompoundRecord& record = _compounds[id];
        validateCompoundInterface(node, record, where);

        // Declare the output result temporaries.
        for (size_t oi = 0; oi < node->numOutputs(); ++oi)
        {
            ShaderOutput* output = node->getOutput(oi);
            const string& primal = scope.slots[output].primal;
            code.line(indent, glslTypeName(output->getType()) + " " + primal + " = " +
                                  zeroLiteral(output->getType()) + ";");
        }

        StringVec arguments;
        for (ShaderInput* input : node->getInputs())
        {
            Slot source = sourceSlot(scope, input, where + "/" + input->getName());
            arguments.push_back(source.primal);
        }
        for (size_t oi = 0; oi < node->numOutputs(); ++oi)
        {
            arguments.push_back(scope.slots[node->getOutput(oi)].primal);
        }
        code.line(indent, record.forwardName + "(" + joinStrings(arguments, ", ") + ");");
        (void)ni;
    }

    void validateCompoundInterface(const ShaderNode* node, const CompoundRecord& record,
                                   const string& where)
    {
        ShaderGraph& graph = *record.graph;
        if (node->numInputs() != graph.numInputSockets() ||
            node->numOutputs() != graph.numOutputSockets())
        {
            sensError(where, "Compound call interface does not match its nodegraph implementation");
        }
        for (size_t k = 0; k < node->numInputs(); ++k)
        {
            if (node->getInput(k)->getType() != graph.getInputSocket(k)->getType())
            {
                sensError(where + "/" + node->getInput(k)->getName(),
                          "Compound input type does not match its nodegraph interface");
            }
        }
        for (size_t k = 0; k < node->numOutputs(); ++k)
        {
            if (node->getOutput(k)->getType() != graph.getOutputSocket(k)->getType())
            {
                sensError(where + "/" + node->getOutput(k)->getName(),
                          "Compound output type does not match its nodegraph interface");
            }
        }
    }

    // -- reverse emission ----------------------------------------------------

    void emitReverseGraph(CodeWriter& code, int indent, EmitScope& scope, ShaderGraph& graph)
    {
        const vector<ShaderNode*>& nodes = graph.getNodes();
        for (long ni = static_cast<long>(nodes.size()) - 1; ni >= 0; --ni)
        {
            ShaderNode* node = nodes[static_cast<size_t>(ni)];
            string nodeDefName;
            SensOp op = classifyShaderNode(*node, _document, nodeDefName);
            string where = node->getUniqueId();
            const Slot outputAdjoint = scope.slots[node->getOutput(0)];
            const string& dout = outputAdjoint.adjoint;

            switch (op)
            {
                case SensOp::Compound:
                    emitCompoundReverseCall(code, indent, scope, node, where);
                    break;

                case SensOp::Constant:
                {
                    Slot valueSlot = sourceSlot(scope, node->getInput("value"), where + "/value");
                    addAccumulation(code, indent, valueSlot, dout);
                    break;
                }

                case SensOp::Add:
                    emitAddReverse(code, indent, scope, node, dout, where);
                    break;
                case SensOp::Subtract:
                    emitSubtractReverse(code, indent, scope, node, dout, where);
                    break;
                case SensOp::Multiply:
                    emitMultiplyReverse(code, indent, scope, node, dout, where);
                    break;
                case SensOp::Divide:
                    emitDivideReverse(code, indent, scope, node, dout, where);
                    break;

                case SensOp::Sin:
                {
                    Slot x = sourceSlot(scope, node->getInput("in"), where + "/in");
                    addAccumulation(code, indent, x, dout + " * cos(" + x.primal + ")");
                    break;
                }
                case SensOp::Cos:
                {
                    Slot x = sourceSlot(scope, node->getInput("in"), where + "/in");
                    addAccumulation(code, indent, x, negateExpr(dout + " * sin(" + x.primal + ")"));
                    break;
                }

                case SensOp::Mix:
                    emitMixReverse(code, indent, scope, node, dout, where);
                    break;

                case SensOp::DotProduct:
                {
                    Slot x = sourceSlot(scope, node->getInput("in1"), where + "/in1");
                    Slot y = sourceSlot(scope, node->getInput("in2"), where + "/in2");
                    addAccumulation(code, indent, x, dout + " * " + y.primal);
                    addAccumulation(code, indent, y, dout + " * " + x.primal);
                    break;
                }

                case SensOp::Normalize:
                {
                    Slot x = sourceSlot(scope, node->getInput("in"), where + "/in");
                    const Slot outSlot = scope.slots[node->getOutput(0)];
                    // y = normalize(x); dy = (dout - y * dot(y, dout)) / length(x)
                    string jacobianVector =
                        "(" + dout + " - (" + outSlot.primal + " * dot(" + outSlot.primal +
                        ", " + dout + "))) / length(" + x.primal + ")";
                    addAccumulation(code, indent, x, jacobianVector);
                    break;
                }

                case SensOp::Combine3:
                {
                    Slot s1 = sourceSlot(scope, node->getInput("in1"), where + "/in1");
                    Slot s2 = sourceSlot(scope, node->getInput("in2"), where + "/in2");
                    Slot s3 = sourceSlot(scope, node->getInput("in3"), where + "/in3");
                    addAccumulation(code, indent, s1, dout + "[0]");
                    addAccumulation(code, indent, s2, dout + "[1]");
                    addAccumulation(code, indent, s3, dout + "[2]");
                    break;
                }

                case SensOp::Extract:
                {
                    Slot inputSlot = sourceSlot(scope, node->getInput("in"), where + "/in");
                    int index = constantExtractIndex(node->getInput("index"), where);
                    StringVec components(3, "0.0");
                    components[static_cast<size_t>(index)] = dout;
                    addAccumulation(code, indent, inputSlot,
                                    "vec3(" + joinStrings(components, ", ") + ")");
                    break;
                }

                case SensOp::IfGreater:
                    emitIfGreaterReverse(code, indent, scope, node, dout, where);
                    break;

                case SensOp::Unknown:
                default:
                    sensError(where, "Unsupported node or type combination in reverse pass ('" +
                                         nodeDefName + "')");
            }
        }
    }

    void emitAddReverse(CodeWriter& code, int indent, EmitScope& scope, ShaderNode* node,
                        const string& dout, const string& where)
    {
        Slot s1 = sourceSlot(scope, node->getInput("in1"), where + "/in1");
        Slot s2 = sourceSlot(scope, node->getInput("in2"), where + "/in2");
        addAccumulation(code, indent, s1, dout);
        if (s1.type == Type::VECTOR3 && s2.type == Type::FLOAT)
        {
            // Vector3 plus a broadcast float: reduce component adjoints.
            addAccumulation(code, indent, s2, reduceVector3(dout));
        }
        else
        {
            addAccumulation(code, indent, s2, dout);
        }
    }

    void emitSubtractReverse(CodeWriter& code, int indent, EmitScope& scope, ShaderNode* node,
                             const string& dout, const string& where)
    {
        Slot s1 = sourceSlot(scope, node->getInput("in1"), where + "/in1");
        Slot s2 = sourceSlot(scope, node->getInput("in2"), where + "/in2");
        addAccumulation(code, indent, s1, dout);
        if (s1.type == Type::VECTOR3 && s2.type == Type::FLOAT)
        {
            addAccumulation(code, indent, s2, reduceVector3(negateExpr(dout)));
        }
        else
        {
            addAccumulation(code, indent, s2, negateExpr(dout));
        }
    }

    void emitMultiplyReverse(CodeWriter& code, int indent, EmitScope& scope, ShaderNode* node,
                             const string& dout, const string& where)
    {
        Slot s1 = sourceSlot(scope, node->getInput("in1"), where + "/in1");
        Slot s2 = sourceSlot(scope, node->getInput("in2"), where + "/in2");
        // o = in1 * in2
        addAccumulation(code, indent, s1, dout + " * " + s2.primal);
        if (s1.type == Type::VECTOR3 && s2.type == Type::FLOAT)
        {
            // Broadcast scalar on the right: reduce the per-component product.
            addAccumulation(code, indent, s2,
                            reduceVector3(dout + " * " + s1.primal));
        }
        else
        {
            addAccumulation(code, indent, s2, dout + " * " + s1.primal);
        }
    }

    void emitDivideReverse(CodeWriter& code, int indent, EmitScope& scope, ShaderNode* node,
                           const string& dout, const string& where)
    {
        Slot s1 = sourceSlot(scope, node->getInput("in1"), where + "/in1");
        Slot s2 = sourceSlot(scope, node->getInput("in2"), where + "/in2");
        // o = in1 / in2, in2 guaranteed non-zero.
        addAccumulation(code, indent, s1, dout + " / " + s2.primal);
        string dDenominator =
            "((" + dout + " * " + s1.primal + ") / (" + s2.primal + " * " + s2.primal + "))";
        if (s1.type == Type::VECTOR3 && s2.type == Type::FLOAT)
        {
            addAccumulation(code, indent, s2, reduceVector3(negateExpr(dDenominator)));
        }
        else
        {
            addAccumulation(code, indent, s2, negateExpr(dDenominator));
        }
    }

    void emitMixReverse(CodeWriter& code, int indent, EmitScope& scope, ShaderNode* node,
                         const string& dout, const string& where)
    {
        Slot fg = sourceSlot(scope, node->getInput("fg"), where + "/fg");
        Slot bg = sourceSlot(scope, node->getInput("bg"), where + "/bg");
        Slot mix = sourceSlot(scope, node->getInput("mix"), where + "/mix");
        // Production expression is mix(bg, fg, mix) = bg*(1-mix) + fg*mix.
        addAccumulation(code, indent, bg, dout + " * (1.0 - " + mix.primal + ")");
        addAccumulation(code, indent, fg, dout + " * " + mix.primal);
        string dMix = dout + " * (" + fg.primal + " - " + bg.primal + ")";
        if (bg.type == Type::VECTOR3 && fg.type == Type::VECTOR3)
        {
            addAccumulation(code, indent, mix, reduceVector3(dMix));
        }
        else
        {
            addAccumulation(code, indent, mix, dMix);
        }
    }

    void emitIfGreaterReverse(CodeWriter& code, int indent, EmitScope& scope,
                              ShaderNode* node, const string& dout, const string& where)
    {
        Slot c1 = sourceSlot(scope, node->getInput("value1"), where + "/value1");
        Slot c2 = sourceSlot(scope, node->getInput("value2"), where + "/value2");
        Slot a = sourceSlot(scope, node->getInput("in1"), where + "/in1");
        Slot b = sourceSlot(scope, node->getInput("in2"), where + "/in2");

        // The adjoint is only routed to the value actually selected, using the
        // same strict '>' test as the production ternary, so equality selects
        // in2 on both forward and reverse paths. The condition is not
        // differentiated.
        code.line(indent, "if (" + c1.primal + " > " + c2.primal + ") {");
        if (!a.adjoint.empty())
        {
            code.line(indent + 1, a.adjoint + " = " + a.adjoint + " + (" + dout + ");");
        }
        code.line(indent, "} else {");
        if (!b.adjoint.empty())
        {
            code.line(indent + 1, b.adjoint + " = " + b.adjoint + " + (" + dout + ");");
        }
        code.line(indent, "}");
    }

    void emitCompoundReverseCall(CodeWriter& code, int indent, EmitScope& scope,
                                 ShaderNode* node, const string& where)
    {
        const CompoundNode* compound =
            dynamic_cast<const CompoundNode*>(&node->getImplementation());
        ShaderGraph* childGraph = compound->getGraph();
        int id = _compoundId.at(childGraph);
        const CompoundRecord& record = _compounds[id];
        validateCompoundInterface(node, record, where);

        int sequence = scope.callSequence++;
        StringVec adjointNames;

        // Per-call adjoint result temporaries: each call site gets its own
        // primal/adjoint storage and the pullback function keeps its own
        // local state, so concurrent/reused calls are independent.
        for (size_t k = 0; k < node->numInputs(); ++k)
        {
            ShaderInput* input = node->getInput(k);
            Slot source = sourceSlot(scope, input, where + "/" + input->getName());
            string name = "mc" + std::to_string(sequence) + "_ai" + std::to_string(k);
            code.line(indent, glslTypeName(source.type) + " " + name + " = " +
                                  zeroLiteral(source.type) + ";");
            adjointNames.push_back(name);
        }

        StringVec arguments;
        for (ShaderInput* input : node->getInputs())
        {
            Slot source = sourceSlot(scope, input, where + "/" + input->getName());
            arguments.push_back(source.primal);
        }
        for (size_t oi = 0; oi < node->numOutputs(); ++oi)
        {
            arguments.push_back(scope.slots[node->getOutput(oi)].adjoint);
        }
        for (const string& name : adjointNames)
        {
            arguments.push_back(name);
        }

        code.line(indent, record.pullbackName + "(" + joinStrings(arguments, ", ") + ");");
        ++_pullbackCalls; // One static compound pullback call site.

        // Accumulate the returned input adjoints into the real upstream slots.
        for (size_t k = 0; k < node->numInputs(); ++k)
        {
            ShaderInput* input = node->getInput(k);
            Slot source = sourceSlot(scope, input, where + "/" + input->getName());
            addAccumulation(code, indent, source, adjointNames[k]);
        }
    }

    // -- compound function definitions -------------------------------------

    void emitCompoundForward(CodeWriter& code, const CompoundRecord& record)
    {
        ShaderGraph& graph = *record.graph;
        const auto& inputSockets = graph.getInputSockets();
        const auto& outputSockets = graph.getOutputSockets();

        StringVec parameters;
        for (size_t k = 0; k < inputSockets.size(); ++k)
        {
            parameters.push_back(glslTypeName(inputSockets[k]->getType()) + " pi" + std::to_string(k));
        }
        for (size_t k = 0; k < outputSockets.size(); ++k)
        {
            parameters.push_back("out " + glslTypeName(outputSockets[k]->getType()) + " po" +
                                     std::to_string(k));
        }

        code.line(0, "void " + record.forwardName + "(" + joinStrings(parameters, ", ") + ")");
        code.line(0, "{");

        EmitScope scope;
        scope.graph = &graph;
        registerNodeOutputSlots(scope, graph);
        for (size_t k = 0; k < inputSockets.size(); ++k)
        {
            Slot slot;
            slot.type = inputSockets[k]->getType();
            slot.primal = "pi" + std::to_string(k);
            slot.adjoint = "unused_" + std::to_string(k);
            scope.slots[inputSockets[k]] = slot;
        }

        emitForwardGraph(code, 1, scope, graph);

        for (size_t k = 0; k < outputSockets.size(); ++k)
        {
            ShaderOutput* source = outputSockets[k]->getConnection();
            if (!source)
            {
                sensError(graph.getName() + "/output" + std::to_string(k),
                          "Compound output socket is not connected");
            }
            code.line(1, "po" + std::to_string(k) + " = " + scope.slots[source].primal + ";");
        }

        code.line(0, "}");
        code.line(0, "");
    }

    void emitCompoundPullback(CodeWriter& code, const CompoundRecord& record)
    {
        ShaderGraph& graph = *record.graph;
        const auto& inputSockets = graph.getInputSockets();
        const auto& outputSockets = graph.getOutputSockets();

        StringVec parameters;
        for (size_t k = 0; k < inputSockets.size(); ++k)
        {
            parameters.push_back(glslTypeName(inputSockets[k]->getType()) + " pi" + std::to_string(k));
        }
        for (size_t k = 0; k < outputSockets.size(); ++k)
        {
            parameters.push_back(glslTypeName(outputSockets[k]->getType()) + " co" + std::to_string(k));
        }
        for (size_t k = 0; k < inputSockets.size(); ++k)
        {
            parameters.push_back("out " + glslTypeName(inputSockets[k]->getType()) + " pa" +
                                     std::to_string(k));
        }

        code.line(0, "void " + record.pullbackName + "(" + joinStrings(parameters, ", ") + ")");
        code.line(0, "{");

        EmitScope scope;
        scope.graph = &graph;
        registerNodeOutputSlots(scope, graph);

        // Input adjoint accumulators, one per compound interface input.
        for (size_t k = 0; k < inputSockets.size(); ++k)
        {
            code.line(1, glslTypeName(inputSockets[k]->getType()) + " ai" + std::to_string(k) +
                             " = " + zeroLiteral(inputSockets[k]->getType()) + ";");
            Slot slot;
            slot.type = inputSockets[k]->getType();
            slot.primal = "pi" + std::to_string(k);
            slot.adjoint = "ai" + std::to_string(k);
            scope.slots[inputSockets[k]] = slot;
        }

        // Recompute this call's own primal values from its input primals.
        emitForwardGraph(code, 1, scope, graph);

        // Adjoint storage for every internal node output.
        const vector<ShaderNode*>& nodes = graph.getNodes();
        for (size_t ni = 0; ni < nodes.size(); ++ni)
        {
            ShaderNode* node = nodes[ni];
            for (size_t oi = 0; oi < node->numOutputs(); ++oi)
            {
                ShaderOutput* output = node->getOutput(oi);
                const Slot slot = scope.slots[output];
                code.line(1, glslTypeName(output->getType()) + " " + slot.adjoint + " = " +
                                 zeroLiteral(output->getType()) + ";");
            }
        }

        // Seed the compound outputs' cotangents jointly.
        for (size_t k = 0; k < outputSockets.size(); ++k)
        {
            ShaderOutput* source = outputSockets[k]->getConnection();
            if (!source)
            {
                sensError(graph.getName() + "/output" + std::to_string(k),
                          "Compound output socket is not connected");
            }
            const Slot slot = scope.slots[source];
            code.line(1, slot.adjoint + " = " + slot.adjoint + " + co" + std::to_string(k) + ";");
        }

        // Reverse pass over the internal graph.
        emitReverseGraph(code, 1, scope, graph);

        // Return the accumulated interface input adjoints.
        for (size_t k = 0; k < inputSockets.size(); ++k)
        {
            code.line(1, "pa" + std::to_string(k) + " = ai" + std::to_string(k) + ";");
        }

        code.line(0, "}");
        code.line(0, "");
    }

    // -- root entry and main -------------------------------------------------

    void emitSensitivityEntry(CodeWriter& code)
    {
        code.line(0, "float mx_sensitivity(float q0, float q1, float q2,");
        code.line(0, "                     out float g0, out float g1, out float g2)");
        code.line(0, "{");
        code.line(1, "g0 = 0.0;");
        code.line(1, "g1 = 0.0;");
        code.line(1, "g2 = 0.0;");

        EmitScope scope;
        scope.graph = &_root;
        registerNodeOutputSlots(scope, _root);

        // Bind live root interface sockets to either the requested parameter
        // slots (q_i/g_i) or ordinary published uniforms with local adjoint
        // accumulators.
        int leafSequence = 0;
        for (ShaderGraphInputSocket* socket : _root.getInputSockets())
        {
            if (socket->getConnections().empty())
            {
                continue;
            }
            if (socket->getType() != Type::FLOAT && socket->getType() != Type::VECTOR3)
            {
                continue;
            }

            auto paramIt = _parameterIndexByUniform.find(socket->getVariable());
            if (paramIt != _parameterIndexByUniform.end())
            {
                int index = paramIt->second;
                Slot slot;
                slot.type = Type::FLOAT;
                slot.primal = "q" + std::to_string(index);
                slot.adjoint = "g" + std::to_string(index);
                scope.slots[socket] = slot;
            }
            else
            {
                string leafAdjoint = "rl" + std::to_string(leafSequence++);
                code.line(1, glslTypeName(socket->getType()) + " " + leafAdjoint + " = " +
                                 zeroLiteral(socket->getType()) + ";");
                Slot slot;
                slot.type = socket->getType();
                slot.primal = socket->getVariable();
                slot.adjoint = leafAdjoint;
                scope.slots[socket] = slot;
            }
        }

        // Single forward evaluation of the whole root graph (never copied per
        // parameter).
        emitForwardGraph(code, 1, scope, _root);

        // Adjoint storage for root node outputs.
        const vector<ShaderNode*>& nodes = _root.getNodes();
        for (size_t ni = 0; ni < nodes.size(); ++ni)
        {
            ShaderNode* node = nodes[ni];
            for (size_t oi = 0; oi < node->numOutputs(); ++oi)
            {
                ShaderOutput* output = node->getOutput(oi);
                const Slot slot = scope.slots[output];
                code.line(1, glslTypeName(output->getType()) + " " + slot.adjoint + " = " +
                                 zeroLiteral(output->getType()) + ";");
            }
        }

        // Seed the root float output cotangent to 1.0.
        ShaderGraphOutputSocket* rootOutputSocket = _root.getOutputSocket();
        ShaderOutput* rootOutput = rootOutputSocket ? rootOutputSocket->getConnection() : nullptr;
        if (!rootOutput)
        {
            sensError(_root.getName() + "/root", "Root output is not connected to a node");
        }
        const Slot rootSlot = scope.slots[rootOutput];
        code.line(1, rootSlot.adjoint + " = 1.0;");

        // Root reverse code. Compound call sites here are counted.
        emitReverseGraph(code, 1, scope, _root);

        code.line(1, "return " + rootSlot.primal + ";");
        code.line(0, "}");
        code.line(0, "");
    }

    void emitMain(CodeWriter& code)
    {
        code.line(0, "void main()");
        code.line(0, "{");
        code.line(1, "float mg0 = 0.0;");
        code.line(1, "float mg1 = 0.0;");
        code.line(1, "float mg2 = 0.0;");

        StringVec arguments;
        for (size_t i = 0; i < 3; ++i)
        {
            if (i < _parameters.size())
            {
                arguments.push_back(_parameters[i].uniformName);
            }
            else
            {
                arguments.push_back("0.0");
            }
        }
        code.line(1, "float mx_sens_value = mx_sensitivity(" + joinStrings(arguments, ", ") +
                         ", mg0, mg1, mg2);");
        code.line(1, "root = vec4(mx_sens_value, mg0, mg1, mg2);");
        code.line(0, "}");
    }
};

} // anonymous namespace

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------

SensitivityResult GlslSensitivityGenerator::generate(const string& name,
                                                       OutputPtr root,
                                                       const StringVec& parameterPaths,
                                                       GenContext& context)
{
    try
    {
        if (!root)
        {
            sensError("", "Root output element is null");
        }
        if (root->getType() != "float")
        {
            sensError(root->getNamePath(),
                      "Sensitivity root output must be float (got type '" + root->getType() + "')");
        }

        DocumentPtr document = root->getDocument();
        if (!document)
        {
            sensError(root->getNamePath(), "Root output has no owning document");
        }

        // Validate and resolve parameters against the document before running
        // the production generation chain.
        vector<ValidatedParameter> parameters =
            validateParameterPaths(document, root, parameterPaths);
        detectRecursiveCompounds(document, root, context.getShaderGenerator().getTarget());

        // Run the unchanged production GLSL generation chain to build the real
        // ShaderGraph, resolve implementations and bind public uniforms.
        ShaderGenerator& shaderGenerator = context.getShaderGenerator();
        ShaderPtr shader = shaderGenerator.generate(name, root, context);
        if (!shader)
        {
            sensError(name, "Production GLSL generation returned no shader");
        }

        // Resolve the requested paths to the actual published uniform binding
        // names on the generated pixel stage's public uniform block.
        ShaderStage& pixelStage = shader->getStage(Stage::PIXEL);
        VariableBlock& publicUniforms = pixelStage.getUniformBlock(HW::PUBLIC_UNIFORMS);
        ShaderGraph& graph = shader->getGraph();

        for (size_t i = 0; i < parameters.size(); ++i)
        {
            ValidatedParameter& parameter = parameters[i];
            ShaderPort* boundPort = nullptr;
            for (size_t k = 0; k < publicUniforms.size(); ++k)
            {
                ShaderPort* port = publicUniforms[k];
                if (port->getPath() == parameter.path && port->getType() == Type::FLOAT)
                {
                    boundPort = port;
                    break;
                }
            }
            if (!boundPort)
            {
                // Fall back to the graph interface socket with the same path.
                for (ShaderGraphInputSocket* socket : graph.getInputSockets())
                {
                    if (socket->getPath() == parameter.path &&
                        socket->getType() == Type::FLOAT &&
                        !socket->getConnections().empty())
                    {
                        boundPort = socket;
                        break;
                    }
                }
            }
            if (!boundPort)
            {
                sensError(parameter.path,
                          "Parameter input was not exposed as a published float uniform by the "
                          "production GLSL binding chain");
            }
            parameter.uniformName = boundPort->getVariable();

            ShaderOutput* socket = nullptr;
            for (ShaderGraphInputSocket* candidate : graph.getInputSockets())
            {
                if (candidate->getVariable() == parameter.uniformName &&
                    candidate->getPath() == parameter.path)
                {
                    socket = candidate;
                    break;
                }
            }
            parameter.socket = socket;
        }

        // Walk the resolved graph and emit the sensitivity shader source.
        SensitivityBuilder builder(graph, document, parameters);
        string sensitivitySource = builder.build();
        shader->setSourceCode(sensitivitySource, Stage::PIXEL);

        SensitivityResult result;
        result.shader = shader;
        result.parameterUniforms.reserve(parameters.size());
        for (const ValidatedParameter& parameter : parameters)
        {
            result.parameterUniforms.push_back(parameter.uniformName);
        }
        result.pullbackDefinitions = builder.pullbackDefinitions();
        result.pullbackCalls = builder.pullbackCalls();
        return result;
    }
    catch (ExceptionShaderGenError&)
    {
        throw;
    }
    catch (const std::exception& e)
    {
        throw ExceptionShaderGenError(string("GlslSensitivityGenerator::generate failed: ") + e.what());
    }
}

MATERIALX_NAMESPACE_END
