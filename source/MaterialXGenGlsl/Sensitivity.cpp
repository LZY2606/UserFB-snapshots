//
// Copyright Contributors to the MaterialX Project
// SPDX-License-Identifier: Apache-2.0
//

#include <MaterialXGenGlsl/Sensitivity.h>

#include <MaterialXGenShader/Exception.h>
#include <MaterialXGenShader/ShaderStage.h>
#include <MaterialXGenShader/Syntax.h>
#include <MaterialXGenShader/TypeDesc.h>
#include <MaterialXGenShader/Nodes/CompoundNode.h>

#include <MaterialXGenHw/HwConstants.h>

#include <MaterialXCore/Document.h>
#include <MaterialXCore/Node.h>
#include <MaterialXCore/Value.h>

#include <algorithm>
#include <array>
#include <iomanip>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

MATERIALX_NAMESPACE_BEGIN

using namespace std;

namespace
{

const string SENS_MARKER_BEGIN = "// @@MX_SENSITIVITY_BEGIN@@";
const string SENS_MARKER_END = "// @@MX_SENSITIVITY_END@@";
const string SENS_FORWARD_LIST = "// @@MX_SENSITIVITY_FORWARD_COMPOUNDS@@";

enum class OpKind
{
    Constant,
    Add,
    Subtract,
    Multiply,
    Divide,
    Sin,
    Cos,
    Mix,
    Dot,
    Normalize,
    Combine3,
    Extract,
    IfGreater,
    Compound
};

struct NodeClassification
{
    OpKind op;
    string implName;
};

struct CompoundInfo
{
    const CompoundNode* impl = nullptr;
    const ShaderGraph* graph = nullptr;
    string forwardName;
    string pullName;
    size_t cid = 0;
    size_t bodyCallSites = 0;
};

struct ResolvedParameter
{
    string path;
    string uniformVariable;
    size_t socketIndex = 0;
};

vector<string> splitPath(const string& path)
{
    vector<string> parts;
    string part;
    for (char c : path)
    {
        if (c == '/')
        {
            parts.push_back(part);
            part.clear();
        }
        else
        {
            part.push_back(c);
        }
    }
    parts.push_back(part);
    return parts;
}

string formatDouble(double value)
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

vector<string> splitComma(const string& text)
{
    vector<string> parts;
    string part;
    for (char c : text)
    {
        if (c == ',')
        {
            parts.push_back(part);
            part.clear();
        }
        else if (c != ' ')
        {
            part.push_back(c);
        }
    }
    parts.push_back(part);
    return parts;
}

NodeClassification classifyNode(const ShaderNode& node)
{
    const ShaderNodeImpl& impl = node.getImplementation();
    if (dynamic_cast<const CompoundNode*>(&impl) != nullptr)
    {
        return {OpKind::Compound, impl.getName()};
    }

    string name = impl.getName();
    const string implPrefix = "IM_";
    if (name.rfind(implPrefix, 0) == 0)
    {
        name = name.substr(implPrefix.size());
    }
    const string glslSuffix = "_genglsl";
    if (name.size() >= glslSuffix.size() &&
        name.compare(name.size() - glslSuffix.size(), glslSuffix.size(), glslSuffix) == 0)
    {
        name.erase(name.size() - glslSuffix.size());
    }

    string opToken = name;
    size_t underscore = name.find('_');
    if (underscore != string::npos)
    {
        opToken = name.substr(0, underscore);
    }

    OpKind op;
    if (opToken == "constant")
        op = OpKind::Constant;
    else if (opToken == "add")
        op = OpKind::Add;
    else if (opToken == "subtract")
        op = OpKind::Subtract;
    else if (opToken == "multiply")
        op = OpKind::Multiply;
    else if (opToken == "divide")
        op = OpKind::Divide;
    else if (opToken == "sin")
        op = OpKind::Sin;
    else if (opToken == "cos")
        op = OpKind::Cos;
    else if (opToken == "mix")
        op = OpKind::Mix;
    else if (opToken == "dotproduct")
        op = OpKind::Dot;
    else if (opToken == "normalize")
        op = OpKind::Normalize;
    else if (opToken == "combine3")
        op = OpKind::Combine3;
    else if (opToken == "extract")
        op = OpKind::Extract;
    else if (opToken == "ifgreater")
        op = OpKind::IfGreater;
    else
    {
        throw ExceptionShaderGenError(
            "Sensitivity: unsupported node implementation '" + impl.getName() +
            "' on node '" + node.getUniqueId() + "'; only the documented float/vector3 "
            "math nodes and compound nodegraphs are supported");
    }
    return {op, impl.getName()};
}

void validateParameterPaths(const Document& document, const StringVec& parameterPaths)
{
    if (parameterPaths.size() < 1 || parameterPaths.size() > 3)
    {
        throw ExceptionShaderGenError(
            "Sensitivity: parameterPaths must contain 1 to 3 distinct paths, got " +
            std::to_string(parameterPaths.size()));
    }

    std::unordered_set<string> seen;
    for (const string& path : parameterPaths)
    {
        if (path.empty())
        {
            throw ExceptionShaderGenError("Sensitivity: parameter path must not be empty");
        }
        vector<string> parts = splitPath(path);
        if (parts.size() != 2 || parts[0].empty() || parts[1].empty())
        {
            throw ExceptionShaderGenError(
                "Sensitivity: parameter path '" + path +
                "' must start at the document root and name a top-level node input "
                "in the form 'node/input'");
        }
        if (!seen.insert(path).second)
        {
            throw ExceptionShaderGenError("Sensitivity: duplicate parameter path '" + path + "'");
        }

        NodePtr node = document.getNode(parts[0]);
        if (!node)
        {
            throw ExceptionShaderGenError(
                "Sensitivity: parameter path '" + path +
                "' does not name a top-level node '" + parts[0] + "'");
        }
        InputPtr input = node->getInput(parts[1]);
        if (!input)
        {
            throw ExceptionShaderGenError(
                "Sensitivity: parameter path '" + path +
                "' does not name an input '" + parts[1] + "' on top-level node '" + parts[0] + "'");
        }
        if (input->getType() != Type::FLOAT.getName())
        {
            throw ExceptionShaderGenError(
                "Sensitivity: parameter path '" + path + "' has type '" + input->getType() +
                "'; only unconnected float inputs are valid sensitivity parameters");
        }
        if (input->getConnectedNode() != nullptr || input->hasNodeName())
        {
            throw ExceptionShaderGenError(
                "Sensitivity: parameter path '" + path +
                "' names a connected input; only unconnected top-level float inputs can "
                "be used as sensitivity parameters");
        }
    }
}

vector<ResolvedParameter> resolveParameters(const ShaderGraph& graph,
                                            const StringVec& parameterPaths)
{
    const vector<ShaderOutput*>& sockets = graph.getInputSockets();
    vector<ResolvedParameter> resolved;
    for (const string& path : parameterPaths)
    {
        const ShaderOutput* match = nullptr;
        size_t matchIndex = 0;
        for (size_t i = 0; i < sockets.size(); ++i)
        {
            const ShaderOutput* socket = sockets[i];
            if (socket->getPath() == path &&
                !socket->getConnections().empty() &&
                socket->getType() == Type::FLOAT)
            {
                match = socket;
                matchIndex = i;
                break;
            }
        }
        if (!match)
        {
            throw ExceptionShaderGenError(
                "Sensitivity: parameter path '" + path +
                "' does not resolve to a reachable published unconnected float uniform "
                "of the root output graph (the node may be unreachable, the input may be "
                "connected, or its type may not be float)");
        }
        resolved.push_back({path, match->getVariable(), matchIndex});
    }
    return resolved;
}

size_t countCompoundNodes(const ShaderGraph& graph)
{
    size_t count = 0;
    for (const ShaderNode* node : graph.getNodes())
    {
        if (dynamic_cast<const CompoundNode*>(&node->getImplementation()) != nullptr)
        {
            ++count;
        }
    }
    return count;
}

// Collects distinct compound implementations in post-order (nested compounds
// first so their pullback functions are emitted before their callers).
void collectCompounds(const ShaderGraph& graph,
                      const Syntax& syntax,
                      vector<CompoundInfo>& definitions,
                      unordered_map<const ShaderGraph*, size_t>& cidByGraph,
                      size_t& rootCallSites,
                      bool isRootGraph)
{
    for (const ShaderNode* node : graph.getNodes())
    {
        const CompoundNode* compound =
            dynamic_cast<const CompoundNode*>(&node->getImplementation());
        if (!compound)
        {
            continue;
        }
        if (isRootGraph)
        {
            ++rootCallSites;
        }

        const ShaderGraph* inner = compound->getGraph();
        if (cidByGraph.count(inner) != 0)
        {
            continue;
        }

        // Recurse first so nested implementations get lower ids and are
        // emitted before the compound that calls them.
        collectCompounds(*inner, syntax, definitions, cidByGraph,
                         rootCallSites, false);

        CompoundInfo info;
        info.impl = compound;
        info.graph = inner;
        info.forwardName = inner->getName();
        syntax.makeValidName(info.forwardName);
        info.cid = definitions.size();
        info.pullName = "mx_pullback_" + info.forwardName + "_" + std::to_string(info.cid);
        info.bodyCallSites = countCompoundNodes(*inner);

        cidByGraph[inner] = info.cid;
        definitions.push_back(info);
    }
}

int readConstantIndex(const ShaderInput* indexInput)
{
    if (indexInput && indexInput->getValue())
    {
        try
        {
            return std::stoi(indexInput->getValue()->getValueString());
        }
        catch (const std::exception&)
        {
            // Fall through to the descriptive error below.
        }
    }
    throw ExceptionShaderGenError(
        "Sensitivity: extract index on port '" +
        (indexInput ? indexInput->getPath() : string("<unknown>")) +
        "' must be a constant integer");
}

// Emits the forward primal section and the analytic reverse pullback section
// for one generated function body (mx_sensitivity for the root graph or one
// reusable mx_pullback_* function for a compound graph).
class BodyEmitter
{
  public:
    BodyEmitter(GenContext& context,
                const vector<CompoundInfo>& definitions,
                const unordered_map<const ShaderGraph*, size_t>& cidByGraph) :
        _syntax(context.getShaderGenerator().getSyntax()),
        _definitions(definitions),
        _cidByGraph(cidByGraph)
    {
    }

    string emitRoot(const ShaderGraph& graph, const vector<size_t>& parameterSocketIndices)
    {
        _graph = &graph;
        _rootMode = true;
        buildIndices();

        std::ostringstream os;
        os << "vec4 mx_sensitivity()\n{\n";
        emitForward(os);
        emitAdjointDeclarations(os);

        const ShaderOutput* rootSource = graph.getOutputSocket()->getConnection();
        if (!rootSource)
        {
            throw ExceptionShaderGenError(
                "Sensitivity: root output '" + graph.getOutputSocket()->getName() +
                "' has no connected upstream node");
        }
        os << "    " << adjointName(rootSource) << " = 1.0;\n";

        emitReverse(os);

        for (size_t k = 0; k < 3; ++k)
        {
            const string gradientName = "mx_g" + std::to_string(k);
            if (k < parameterSocketIndices.size())
            {
                os << "    float " << gradientName << " = sxd_g"
                   << parameterSocketIndices[k] << ";\n";
            }
            else
            {
                os << "    float " << gradientName << " = 0.0;\n";
            }
        }
        os << "    return vec4(" << primalName(rootSource)
           << ", mx_g0, mx_g1, mx_g2);\n";
        os << "}\n";
        return os.str();
    }

    string emitCompound(const CompoundInfo& info)
    {
        _graph = info.graph;
        _rootMode = false;
        buildIndices();

        const vector<ShaderOutput*>& inputSockets = _graph->getInputSockets();
        const vector<ShaderInput*>& outputSockets = _graph->getOutputSockets();

        std::ostringstream os;
        os << "void " << info.pullName << "(\n";
        string separator = "    ";
        for (size_t i = 0; i < inputSockets.size(); ++i)
        {
            os << separator << typeName(inputSockets[i]->getType())
               << " mxp" << i;
            separator = ",\n    ";
        }
        for (size_t i = 0; i < outputSockets.size(); ++i)
        {
            os << separator << typeName(outputSockets[i]->getType())
               << " mxc" << i;
            separator = ",\n    ";
        }
        for (size_t i = 0; i < inputSockets.size(); ++i)
        {
            os << separator << "out " << typeName(inputSockets[i]->getType())
               << " mxad" << i;
            separator = ",\n    ";
        }
        os << ")\n{\n";

        // Out parameters are uninitialized on entry; start every per-call
        // adjoint accumulator at zero so repeated call sites stay independent.
        for (size_t i = 0; i < inputSockets.size(); ++i)
        {
            os << "    mxad" << i << " = " << zeroLiteral(inputSockets[i]->getType()) << ";\n";
        }

        emitForward(os);
        emitAdjointDeclarations(os);

        // Seed each graph output cotangent into the adjoint of the internal
        // node output that drives that output socket.
        for (size_t i = 0; i < outputSockets.size(); ++i)
        {
            const ShaderOutput* source = outputSockets[i]->getConnection();
            if (source)
            {
                os << "    " << adjointName(source) << " += mxc" << i << ";\n";
            }
        }

        emitReverse(os);
        os << "}\n";
        return os.str();
    }

  private:
    const Syntax& _syntax;
    const vector<CompoundInfo>& _definitions;
    const unordered_map<const ShaderGraph*, size_t>& _cidByGraph;

    const ShaderGraph* _graph = nullptr;
    bool _rootMode = false;
    unordered_map<const ShaderNode*, size_t> _nodeIndex;
    unordered_map<const ShaderOutput*, size_t> _socketIndex;

    void buildIndices()
    {
        _nodeIndex.clear();
        _socketIndex.clear();
        const vector<ShaderNode*>& nodes = _graph->getNodes();
        for (size_t i = 0; i < nodes.size(); ++i)
        {
            _nodeIndex[nodes[i]] = i;
        }
        const vector<ShaderOutput*>& sockets = _graph->getInputSockets();
        for (size_t i = 0; i < sockets.size(); ++i)
        {
            _socketIndex[sockets[i]] = i;
        }
    }

    string typeName(TypeDesc type) const
    {
        return _syntax.getTypeName(type);
    }

    string zeroLiteral(TypeDesc type) const
    {
        if (type == Type::VECTOR3)
        {
            return "vec3(0.0)";
        }
        if (type == Type::INTEGER)
        {
            return "0";
        }
        return "0.0";
    }

    string literalExpression(const ShaderPort* port) const
    {
        if (port && port->getValue())
        {
            const string valueString = port->getValue()->getValueString();
            if (port->getType() == Type::FLOAT)
            {
                try
                {
                    return formatDouble(std::stod(valueString));
                }
                catch (const std::exception&)
                {
                    // Fall through to syntax default.
                }
            }
            else if (port->getType() == Type::VECTOR3)
            {
                vector<string> components = splitComma(valueString);
                if (components.size() >= 3)
                {
                    try
                    {
                        return "vec3(" + formatDouble(std::stod(components[0])) + "," +
                               formatDouble(std::stod(components[1])) + "," +
                               formatDouble(std::stod(components[2])) + ")";
                    }
                    catch (const std::exception&)
                    {
                        // Fall through to syntax default.
                    }
                }
            }
            else if (port->getType() == Type::INTEGER)
            {
                return valueString;
            }
        }
        return _syntax.getDefaultValue(port ? port->getType() : Type::FLOAT);
    }

    pair<size_t, size_t> outputLocation(const ShaderOutput* output) const
    {
        const ShaderNode* node = output->getNode();
        auto nodeIt = _nodeIndex.find(node);
        if (nodeIt == _nodeIndex.end())
        {
            throw ExceptionShaderGenError(
                "Sensitivity: internal error locating output port '" + output->getName() + "'");
        }
        const vector<ShaderOutput*>& outputs = node->getOutputs();
        for (size_t i = 0; i < outputs.size(); ++i)
        {
            if (outputs[i] == output)
            {
                return {nodeIt->second, i};
            }
        }
        throw ExceptionShaderGenError(
            "Sensitivity: internal error locating output port '" + output->getName() + "'");
    }

    // Primal value expression for a source port in the emitted function scope.
    string primalName(const ShaderOutput* source) const
    {
        if (source->getNode() == _graph)
        {
            // A graph input socket is a boundary leaf: the real public uniform
            // variable in the root, or a primal parameter of a compound pullback.
            size_t socket = _socketIndex.at(source);
            if (_rootMode)
            {
                return source->getVariable();
            }
            return "mxp" + std::to_string(socket);
        }
        auto location = outputLocation(source);
        return "sxv_n" + std::to_string(location.first) + "_o" + std::to_string(location.second);
    }

    // Adjoint accumulator lvalue for a source port.
    string adjointName(const ShaderOutput* source) const
    {
        if (source->getNode() == _graph)
        {
            size_t socket = _socketIndex.at(source);
            if (_rootMode)
            {
                return "sxd_g" + std::to_string(socket);
            }
            return "mxad" + std::to_string(socket);
        }
        auto location = outputLocation(source);
        return "sxd_n" + std::to_string(location.first) + "_o" + std::to_string(location.second);
    }

    string inputPrim(const ShaderInput* input) const
    {
        if (input->getConnection())
        {
            return primalName(input->getConnection());
        }
        return literalExpression(input);
    }

    // Returns the adjoint accumulator target for an input's upstream source,
    // or an empty string when the input is a literal constant with no gradient.
    string inputAdjointTarget(const ShaderInput* input) const
    {
        if (input->getConnection())
        {
            return adjointName(input->getConnection());
        }
        return string();
    }

    void accumulate(ostringstream& reverse, const ShaderInput* input, const string& derivative) const
    {
        string target = inputAdjointTarget(input);
        if (target.empty())
        {
            return;
        }
        reverse << "    " << target << " += " << derivative << ";\n";
    }

    const ShaderInput* needInput(const ShaderNode& node, const string& name) const
    {
        const ShaderInput* input = node.getInput(name);
        if (!input)
        {
            throw ExceptionShaderGenError(
                "Sensitivity: node '" + node.getUniqueId() +
                "' is missing required input '" + name + "' for its operation");
        }
        return input;
    }

    void emitAdjointDeclarations(ostringstream& os) const
    {
        for (const ShaderNode* node : _graph->getNodes())
        {
            size_t nodeIndex = _nodeIndex.at(node);
            for (size_t outputIndex = 0; outputIndex < node->getOutputs().size(); ++outputIndex)
            {
                const ShaderOutput* output = node->getOutput(outputIndex);
                os << "    " << typeName(output->getType())
                   << " sxd_n" << nodeIndex << "_o" << outputIndex << " = "
                   << zeroLiteral(output->getType()) << ";\n";
            }
        }
        if (_rootMode)
        {
            const vector<ShaderOutput*>& sockets = _graph->getInputSockets();
            for (size_t i = 0; i < sockets.size(); ++i)
            {
                os << "    " << typeName(sockets[i]->getType()) << " sxd_g" << i << " = "
                   << zeroLiteral(sockets[i]->getType()) << ";\n";
            }
        }
    }

    void emitForward(ostringstream& os)
    {
        const vector<ShaderNode*>& nodes = _graph->getNodes();
        for (size_t nodeIndex = 0; nodeIndex < nodes.size(); ++nodeIndex)
        {
            const ShaderNode* node = nodes[nodeIndex];
            NodeClassification classification = classifyNode(*node);
            if (classification.op == OpKind::Compound)
            {
                emitCompoundForwardCall(node, os);
                continue;
            }

            if (node->numOutputs() != 1)
            {
                throw ExceptionShaderGenError(
                    "Sensitivity: node '" + node->getUniqueId() +
                    "' has " + std::to_string(node->numOutputs()) +
                    " outputs; only single-output supported nodes can be differentiated inline");
            }
            const ShaderOutput* output = node->getOutput(0);
            string expression = forwardExpression(*node, classification.op);
            os << "    " << typeName(output->getType()) << " "
               << primalName(output) << " = " << expression << ";\n";
        }
    }

    void emitCompoundForwardCall(const ShaderNode* node, ostringstream& os) const
    {
        const CompoundNode* compound =
            dynamic_cast<const CompoundNode*>(&node->getImplementation());
        const ShaderGraph* inner = compound->getGraph();
        size_t cid = _cidByGraph.at(inner);
        const CompoundInfo& info = _definitions[cid];

        for (const ShaderOutput* output : node->getOutputs())
        {
            os << "    " << typeName(output->getType()) << " "
               << primalName(output) << ";\n";
        }

        // Call the production-generated forward compound function so the
        // primal values reuse the exact resolved implementation body.
        os << "    " << info.forwardName << "(";
        bool first = true;
        for (const ShaderInput* input : node->getInputs())
        {
            os << (first ? "" : ", ") << inputPrim(input);
            first = false;
        }
        for (const ShaderOutput* output : node->getOutputs())
        {
            os << ", " << primalName(output);
        }
        os << ");\n";
    }

    string forwardExpression(const ShaderNode& node, OpKind op) const
    {
        const ShaderOutput* output = node.getOutput(0);
        TypeDesc outputType = output->getType();
        auto prim = [&](const string& name) { return inputPrim(needInput(node, name)); };

        switch (op)
        {
        case OpKind::Constant:
            if (outputType != Type::FLOAT && outputType != Type::VECTOR3)
            {
                throw unsupportedType(node, outputType);
            }
            return inputPrim(needInput(node, "value"));

        case OpKind::Add:
        case OpKind::Subtract:
        case OpKind::Multiply:
        case OpKind::Divide:
        {
            if (outputType != Type::FLOAT && outputType != Type::VECTOR3)
            {
                throw unsupportedType(node, outputType);
            }
            const ShaderInput* in1 = needInput(node, "in1");
            const ShaderInput* in2 = needInput(node, "in2");
            validateArithmeticTypes(node, outputType, in1->getType(), in2->getType());
            char symbol = op == OpKind::Add ? '+' :
                          op == OpKind::Subtract ? '-' :
                          op == OpKind::Multiply ? '*' : '/';
            return "(" + inputPrim(in1) + " " + symbol + " " + inputPrim(in2) + ")";
        }

        case OpKind::Sin:
        case OpKind::Cos:
        {
            if (outputType != Type::FLOAT && outputType != Type::VECTOR3)
            {
                throw unsupportedType(node, outputType);
            }
            const ShaderInput* input = needInput(node, "in");
            if (input->getType() != outputType)
            {
                throw ExceptionShaderGenError(
                    "Sensitivity: " + string(op == OpKind::Sin ? "sin" : "cos") +
                    " node '" + node.getUniqueId() + "' has mismatched input/output types");
            }
            return string(op == OpKind::Sin ? "sin(" : "cos(") + inputPrim(input) + ")";
        }

        case OpKind::Mix:
        {
            if (outputType != Type::FLOAT && outputType != Type::VECTOR3)
            {
                throw unsupportedType(node, outputType);
            }
            const ShaderInput* bg = needInput(node, "bg");
            const ShaderInput* fg = needInput(node, "fg");
            const ShaderInput* factor = needInput(node, "mix");
            if (bg->getType() != outputType || fg->getType() != outputType)
            {
                throw ExceptionShaderGenError(
                    "Sensitivity: mix node '" + node.getUniqueId() +
                    "' must have matching bg/fg and output types");
            }
            if (factor->getType() != Type::FLOAT)
            {
                throw ExceptionShaderGenError(
                    "Sensitivity: mix node '" + node.getUniqueId() +
                    "' has a non-float factor; only float mix factors are supported");
            }
            // Match the production nodedef implementation order: mix(bg, fg, mix).
            return "mix(" + inputPrim(bg) + ", " + inputPrim(fg) + ", " +
                   inputPrim(factor) + ")";
        }

        case OpKind::Dot:
        {
            if (outputType != Type::FLOAT)
            {
                throw unsupportedType(node, outputType);
            }
            const ShaderInput* in1 = needInput(node, "in1");
            const ShaderInput* in2 = needInput(node, "in2");
            if (in1->getType() != Type::VECTOR3 || in2->getType() != Type::VECTOR3)
            {
                throw ExceptionShaderGenError(
                    "Sensitivity: dotproduct node '" + node.getUniqueId() +
                    "' requires vector3 inputs");
            }
            return "dot(" + inputPrim(in1) + ", " + inputPrim(in2) + ")";
        }

        case OpKind::Normalize:
        {
            if (outputType != Type::VECTOR3)
            {
                throw unsupportedType(node, outputType);
            }
            const ShaderInput* input = needInput(node, "in");
            if (input->getType() != Type::VECTOR3)
            {
                throw ExceptionShaderGenError(
                    "Sensitivity: normalize node '" + node.getUniqueId() +
                    "' requires a vector3 input");
            }
            return "normalize(" + inputPrim(input) + ")";
        }

        case OpKind::Combine3:
        {
            if (outputType != Type::VECTOR3)
            {
                throw unsupportedType(node, outputType);
            }
            return "vec3(" + prim("in1") + "," + prim("in2") + "," + prim("in3") + ")";
        }

        case OpKind::Extract:
        {
            if (outputType != Type::FLOAT)
            {
                throw unsupportedType(node, outputType);
            }
            const ShaderInput* vectorInput = needInput(node, "in");
            const ShaderInput* indexInput = needInput(node, "index");
            if (vectorInput->getType() != Type::VECTOR3)
            {
                throw ExceptionShaderGenError(
                    "Sensitivity: extract node '" + node.getUniqueId() +
                    "' requires a vector3 input");
            }
            int index = readConstantIndex(indexInput);
            if (index < 0 || index > 2)
            {
                throw ExceptionShaderGenError(
                    "Sensitivity: extract node '" + node.getUniqueId() +
                    "' has constant index " + std::to_string(index) + " outside [0, 2]");
            }
            static const char components[] = "xyz";
            return "(" + inputPrim(vectorInput) + "." + string(1, components[index]) + ")";
        }

        case OpKind::IfGreater:
        {
            if (outputType != Type::FLOAT && outputType != Type::VECTOR3)
            {
                throw unsupportedType(node, outputType);
            }
            const ShaderInput* value1 = needInput(node, "value1");
            const ShaderInput* value2 = needInput(node, "value2");
            const ShaderInput* in1 = needInput(node, "in1");
            const ShaderInput* in2 = needInput(node, "in2");
            if (value1->getType() != Type::FLOAT || value2->getType() != Type::FLOAT)
            {
                throw ExceptionShaderGenError(
                    "Sensitivity: ifgreater node '" + node.getUniqueId() +
                    "' requires float comparison inputs");
            }
            if (in1->getType() != outputType || in2->getType() != outputType)
            {
                throw ExceptionShaderGenError(
                    "Sensitivity: ifgreater node '" + node.getUniqueId() +
                    "' selected value types must match the output type");
            }
            // Identical condition and routing to the production implementation:
            // (value1 > value2) ? in1 : in2, so equality selects in2.
            return "((" + inputPrim(value1) + " > " + inputPrim(value2) + ") ? (" +
                   inputPrim(in1) + ") : (" + inputPrim(in2) + "))";
        }

        case OpKind::Compound:
            throw ExceptionShaderGenError(
                "Sensitivity: compound node '" + node.getUniqueId() +
                "' is handled by its reusable pullback function");
        }
        throw ExceptionShaderGenError(
            "Sensitivity: unsupported operation on node '" + node.getUniqueId() + "'");
    }

    static ExceptionShaderGenError unsupportedType(const ShaderNode& node, TypeDesc type)
    {
        return ExceptionShaderGenError(
            "Sensitivity: node '" + node.getUniqueId() + "' produces unsupported type '" +
            type.getName() + "'; only float and vector3 are supported");
    }

    static void validateArithmeticTypes(const ShaderNode& node, TypeDesc outputType,
                                        TypeDesc in1Type, TypeDesc in2Type)
    {
        auto validInput = [&](TypeDesc type) {
            if (outputType == Type::FLOAT)
            {
                return type == Type::FLOAT;
            }
            return type == Type::VECTOR3 || type == Type::FLOAT;
        };
        if (!validInput(in1Type) || !validInput(in2Type))
        {
            throw ExceptionShaderGenError(
                "Sensitivity: arithmetic node '" + node.getUniqueId() +
                "' uses an unsupported type combination (output '" + outputType.getName() +
                "', inputs '" + in1Type.getName() + "', '" + in2Type.getName() + "')");
        }
    }

    void emitReverse(ostringstream& os)
    {
        const vector<ShaderNode*>& nodes = _graph->getNodes();
        for (size_t reverse = nodes.size(); reverse > 0; --reverse)
        {
            const ShaderNode* node = nodes[reverse - 1];
            NodeClassification classification = classifyNode(*node);
            if (classification.op == OpKind::Compound)
            {
                emitCompoundReverseCall(node, os);
            }
            else
            {
                emitPrimitiveReverse(*node, classification.op, os);
            }
        }
    }

    void emitCompoundReverseCall(const ShaderNode* node, ostringstream& os) const
    {
        const CompoundNode* compound =
            dynamic_cast<const CompoundNode*>(&node->getImplementation());
        const ShaderGraph* inner = compound->getGraph();
        size_t cid = _cidByGraph.at(inner);
        const CompoundInfo& info = _definitions[cid];
        const vector<ShaderOutput*>& inputSockets = inner->getInputSockets();
        const vector<ShaderInput*>& outputSockets = inner->getOutputSockets();

        size_t nodeIndex = _nodeIndex.at(node);

        // Per-call adjoint receiver temps: every call site gets its own
        // primal/adjoint temporaries, and repeated input edges accumulate
        // into the caller's real source adjoint afterwards.
        vector<string> outTemps;
        for (size_t i = 0; i < inputSockets.size(); ++i)
        {
            string name = "sxcd_n" + std::to_string(nodeIndex) + "_i" + std::to_string(i);
            os << "    " << typeName(inputSockets[i]->getType()) << " " << name << " = "
               << zeroLiteral(inputSockets[i]->getType()) << ";\n";
            outTemps.push_back(name);
        }

        os << "    " << info.pullName << "(";
        bool first = true;
        // Primal inputs in the compound interface (inner input socket order).
        for (const ShaderOutput* socket : inputSockets)
        {
            const ShaderInput* instanceInput = node->getInput(socket->getName());
            os << (first ? "" : ", ")
               << (instanceInput ? inputPrim(instanceInput) : literalExpression(socket));
            first = false;
        }
        // All output cotangents are passed jointly for this call.
        for (const ShaderInput* socket : outputSockets)
        {
            const ShaderOutput* instanceOutput = node->getOutput(socket->getName());
            os << ", " << (instanceOutput ? adjointName(instanceOutput)
                                          : zeroLiteral(socket->getType()));
        }
        // Out adjoint receivers, one per compound input.
        for (size_t i = 0; i < inputSockets.size(); ++i)
        {
            os << ", " << outTemps[i];
        }
        os << ");\n";

        // Accumulate the returned input adjoints into the real upstream ports.
        for (size_t i = 0; i < inputSockets.size(); ++i)
        {
            const ShaderInput* instanceInput = node->getInput(inputSockets[i]->getName());
            if (instanceInput && instanceInput->getConnection())
            {
                os << "    " << adjointName(instanceInput->getConnection())
                   << " += " << outTemps[i] << ";\n";
            }
        }
    }

    // Routes a derivative expression whose natural type is the graph output
    // type onto an input adjoint of the input's own type, reducing vector3
    // adjoints down to a float for broadcast scalar inputs.
    void accumulateInputDerivative(ostringstream& reverse,
                                    const ShaderInput* input,
                                    TypeDesc outputType,
                                    const string& vectorDerivative) const
    {
        string derivative = vectorDerivative;
        if (outputType == Type::VECTOR3 && input->getType() == Type::FLOAT)
        {
            derivative = "mx_sens_sum3(" + vectorDerivative + ")";
        }
        accumulate(reverse, input, derivative);
    }

    void emitPrimitiveReverse(const ShaderNode& node, OpKind op, ostringstream& reverse) const
    {
        const ShaderOutput* output = node.getOutput(0);
        const TypeDesc outputType = output->getType();
        const string outputAdjoint = adjointName(output);

        auto input = [&](const string& name) { return needInput(node, name); };
        auto prim = [&](const string& name) { return inputPrim(input(name)); };

        switch (op)
        {
        case OpKind::Constant:
            // The constant output is exactly its value input; propagate.
            accumulate(reverse, input("value"), outputAdjoint);
            break;

        case OpKind::Add:
        case OpKind::Subtract:
        {
            const ShaderInput* in1 = input("in1");
            const ShaderInput* in2 = input("in2");
            accumulateInputDerivative(reverse, in1, outputType, outputAdjoint);
            string second = op == OpKind::Add ? outputAdjoint : "-(" + outputAdjoint + ")";
            accumulateInputDerivative(reverse, in2, outputType, second);
            break;
        }

        case OpKind::Multiply:
        {
            const ShaderInput* in1 = input("in1");
            const ShaderInput* in2 = input("in2");
            string a = inputPrim(in1);
            string b = inputPrim(in2);
            accumulateInputDerivative(reverse, in1, outputType,
                                      outputAdjoint + " * " + b);
            accumulateInputDerivative(reverse, in2, outputType,
                                      outputAdjoint + " * " + a);
            break;
        }

        case OpKind::Divide:
        {
            const ShaderInput* in1 = input("in1");
            const ShaderInput* in2 = input("in2");
            string a = inputPrim(in1);
            string b = inputPrim(in2);
            accumulateInputDerivative(reverse, in1, outputType,
                                      outputAdjoint + " / " + b);
            accumulateInputDerivative(reverse, in2, outputType,
                                      "-(" + outputAdjoint + " * " + a + ") / (" + b + " * " + b + ")");
            break;
        }

        case OpKind::Sin:
            accumulate(reverse, input("in"),
                       outputAdjoint + " * cos(" + prim("in") + ")");
            break;

        case OpKind::Cos:
            accumulate(reverse, input("in"),
                       "-(" + outputAdjoint + " * sin(" + prim("in") + "))");
            break;

        case OpKind::Mix:
        {
            const ShaderInput* bg = input("bg");
            const ShaderInput* fg = input("fg");
            const ShaderInput* factor = input("mix");
            string b = inputPrim(bg);
            string f = inputPrim(fg);
            string m = inputPrim(factor);
            // mix(bg, fg, m) = bg + (fg - bg) * m
            accumulate(reverse, bg, outputAdjoint + " * (1.0 - " + m + ")");
            accumulate(reverse, fg, outputAdjoint + " * " + m);
            string factorDerivative = outputAdjoint + " * (" + f + " - " + b + ")";
            accumulateInputDerivative(reverse, factor, outputType, factorDerivative);
            break;
        }

        case OpKind::Dot:
        {
            const ShaderInput* in1 = input("in1");
            const ShaderInput* in2 = input("in2");
            accumulate(reverse, in1, outputAdjoint + " * " + inputPrim(in2));
            accumulate(reverse, in2, outputAdjoint + " * " + inputPrim(in1));
            break;
        }

        case OpKind::Normalize:
        {
            const ShaderInput* in = input("in");
            string a = inputPrim(in);
            string normalized = primalName(output);
            // d normalize(a)/da = (I - n n^T) / |a|, n = normalize(a).
            string derivative =
                "(" + outputAdjoint +
                " - " + normalized + " * dot(" + normalized + ", " + outputAdjoint + "))"
                " / length(" + a + ")";
            accumulate(reverse, in, derivative);
            break;
        }

        case OpKind::Combine3:
            accumulate(reverse, input("in1"), outputAdjoint + ".x");
            accumulate(reverse, input("in2"), outputAdjoint + ".y");
            accumulate(reverse, input("in3"), outputAdjoint + ".z");
            break;

        case OpKind::Extract:
        {
            const ShaderInput* indexInput = input("index");
            int index = readConstantIndex(indexInput);
            string routed;
            if (index == 0)
            {
                routed = "vec3(" + outputAdjoint + ", 0.0, 0.0)";
            }
            else if (index == 1)
            {
                routed = "vec3(0.0, " + outputAdjoint + ", 0.0)";
            }
            else
            {
                routed = "vec3(0.0, 0.0, " + outputAdjoint + ")";
            }
            accumulate(reverse, input("in"), routed);
            break;
        }

        case OpKind::IfGreater:
        {
            string condition = "((" + prim("value1") + " > " + prim("value2") + "))";
            string zero = zeroLiteral(outputType);
            // The condition is not differentiated; the cotangent routes only
            // to the value selected by the same comparison as production.
            accumulate(reverse, input("in1"),
                       "(" + condition + " ? " + outputAdjoint + " : " + zero + ")");
            accumulate(reverse, input("in2"),
                       "(" + condition + " ? " + zero + " : " + outputAdjoint + ")");
            break;
        }

        case OpKind::Compound:
            throw ExceptionShaderGenError(
                "Sensitivity: compound pullback must be emitted through its call site");
        }
    }
};

// Finds the matching closing brace for the opening brace at openPosition,
// skipping comments and string/char literals.
size_t findMatchingBrace(const string& source, size_t openPosition)
{
    int depth = 0;
    bool lineComment = false;
    bool blockComment = false;
    char stringQuote = 0;
    for (size_t i = openPosition; i < source.size(); ++i)
    {
        char c = source[i];
        char next = i + 1 < source.size() ? source[i + 1] : '\0';

        if (lineComment)
        {
            if (c == '\n')
            {
                lineComment = false;
            }
            continue;
        }
        if (blockComment)
        {
            if (c == '*' && next == '/')
            {
                blockComment = false;
                ++i;
            }
            continue;
        }
        if (stringQuote != 0)
        {
            if (c == '\\')
            {
                ++i;
                continue;
            }
            if (c == stringQuote)
            {
                stringQuote = 0;
            }
            continue;
        }
        if (c == '/' && next == '/')
        {
            lineComment = true;
            ++i;
            continue;
        }
        if (c == '/' && next == '*')
        {
            blockComment = true;
            ++i;
            continue;
        }
        if (c == '"' || c == '\'')
        {
            stringQuote = c;
            continue;
        }
        if (c == '{')
        {
            ++depth;
        }
        else if (c == '}')
        {
            --depth;
            if (depth == 0)
            {
                return i;
            }
        }
    }
    throw ExceptionShaderGenError("Sensitivity: could not locate the end of the production main function");
}

string buildSensitivityMain(const string& outputVariable)
{
    std::ostringstream os;
    os << "void main()\n{\n";
    os << "    vec4 mx_sensitivity_result = mx_sensitivity();\n";
    os << "    " << outputVariable
       << " = vec4(mx_sensitivity_result.x, mx_sensitivity_result.y,"
       << " mx_sensitivity_result.z, mx_sensitivity_result.w);\n";
    os << "}\n";
    return os.str();
}

string replaceProductionMain(const string& pixelSource,
                            const string& sensitivityBlock,
                            const string& outputVariable)
{
    size_t mainPosition = pixelSource.find("void main()");
    if (mainPosition == string::npos)
    {
        throw ExceptionShaderGenError("Sensitivity: production pixel source contains no void main()");
    }
    size_t openBrace = pixelSource.find('{', mainPosition);
    if (openBrace == string::npos)
    {
        throw ExceptionShaderGenError("Sensitivity: production main has no opening brace");
    }
    // Brace matching doubles as a sanity check that the production main is a
    // complete final function; the replacement cuts at its signature start.
    size_t closeBrace = findMatchingBrace(pixelSource, openBrace);
    if (closeBrace == string::npos)
    {
        throw ExceptionShaderGenError("Sensitivity: production main has no closing brace");
    }

    string prefix = pixelSource.substr(0, mainPosition);
    string result = prefix + sensitivityBlock + "\n" + buildSensitivityMain(outputVariable);

    // Sanity check: exactly one main remains and the entry point is present.
    if (result.find("void main()") == string::npos ||
        result.find("mx_sensitivity(") == string::npos)
    {
        throw ExceptionShaderGenError("Sensitivity: assembled pixel source is missing main or mx_sensitivity");
    }
    return result;
}

} // anonymous namespace

SensitivityResult GlslSensitivityGenerator::generate(const string& name,
                                                      OutputPtr root,
                                                      const StringVec& parameterPaths,
                                                      GenContext& context)
{
    try
    {
        if (!root)
        {
            throw ExceptionShaderGenError("Sensitivity: root output element is null");
        }

        // Document-level validation of the requested paths.  This does not touch
        // the document or the context options.
        DocumentPtr document = root->getDocument();
        validateParameterPaths(*document, parameterPaths);

        // Reuse the production ShaderGraph / implementation resolution /
        // uniform binding / GLSL generation chain for the base shader.
        ShaderGenerator& shaderGenerator = context.getShaderGenerator();
        ShaderPtr shader = shaderGenerator.generate(name, root, context);
        ShaderStage& pixelStage = shader->getStage(Stage::PIXEL);
        const ShaderGraph& graph = shader->getGraph();

        // Bind each requested path to the real published uniform socket.
        vector<ResolvedParameter> parameters = resolveParameters(graph, parameterPaths);

        // Discover distinct compound implementations and their static call sites.
        vector<CompoundInfo> definitions;
        unordered_map<const ShaderGraph*, size_t> cidByGraph;
        size_t rootCallSites = 0;
        collectCompounds(graph, shaderGenerator.getSyntax(), definitions,
                         cidByGraph, rootCallSites, true);

        // Emit the reusable compound pullback functions (callees first) and the
        // root mx_sensitivity entry point.
        std::ostringstream block;
        block << SENS_MARKER_BEGIN << "\n";
        block << "// Analytic reverse-mode sensitivity pullback generated by\n";
        block << "// MaterialXGenGlsl::GlslSensitivityGenerator from the production ShaderGraph.\n";
        block << SENS_FORWARD_LIST;
        for (const CompoundInfo& info : definitions)
        {
            block << ' ' << info.forwardName;
        }
        block << "@@\n";
        block << "float mx_sens_sum3(vec3 v) { return (v.x + v.y + v.z); }\n";

        for (const CompoundInfo& info : definitions)
        {
            BodyEmitter compoundEmitter(context, definitions, cidByGraph);
            block << compoundEmitter.emitCompound(info);
        }

        vector<size_t> parameterSocketIndices;
        parameterSocketIndices.reserve(parameters.size());
        StringVec parameterUniforms;
        parameterUniforms.reserve(parameters.size());
        for (const ResolvedParameter& parameter : parameters)
        {
            parameterSocketIndices.push_back(parameter.socketIndex);
            parameterUniforms.push_back(parameter.uniformVariable);
        }

        BodyEmitter rootEmitter(context, definitions, cidByGraph);
        block << rootEmitter.emitRoot(graph, parameterSocketIndices);
        block << SENS_MARKER_END << "\n";

        // The pixel output block keeps its single production port; read its
        // real variable name so our replacement main writes the right output.
        const VariableBlock& pixelOutputs = pixelStage.getOutputBlock(HW::PIXEL_OUTPUTS);
        if (pixelOutputs.empty())
        {
            throw ExceptionShaderGenError("Sensitivity: production pixel output block is empty");
        }
        string outputVariable = pixelOutputs[0]->getVariable();

        string newSource = replaceProductionMain(pixelStage.getSourceCode(),
                                                 block.str(), outputVariable);
        pixelStage.setSourceCode(newSource);

        SensitivityResult result;
        result.shader = shader;
        result.parameterUniforms = std::move(parameterUniforms);
        result.pullbackDefinitions = definitions.size();
        size_t bodyCallSites = 0;
        for (const CompoundInfo& info : definitions)
        {
            bodyCallSites += info.bodyCallSites;
        }
        result.pullbackCalls = rootCallSites + bodyCallSites;
        return result;
    }
    catch (const ExceptionShaderGenError&)
    {
        // Already a shader-gen error with a node/port path message.
        throw;
    }
    catch (const Exception& e)
    {
        throw ExceptionShaderGenError(string("Sensitivity generation failed: ") + e.what());
    }
    catch (const std::exception& e)
    {
        throw ExceptionShaderGenError(string("Sensitivity generation failed: ") + e.what());
    }
}

MATERIALX_NAMESPACE_END
