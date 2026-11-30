package org.benf.cfr.reader.bytecode.analysis.parse.expression;

import org.benf.cfr.reader.bytecode.analysis.loc.BytecodeLoc;
import org.benf.cfr.reader.bytecode.analysis.parse.Expression;
import org.benf.cfr.reader.bytecode.analysis.parse.StatementContainer;
import org.benf.cfr.reader.bytecode.analysis.parse.expression.misc.Precedence;
import org.benf.cfr.reader.bytecode.analysis.parse.rewriters.CloneHelper;
import org.benf.cfr.reader.bytecode.analysis.parse.rewriters.ExpressionRewriter;
import org.benf.cfr.reader.bytecode.analysis.parse.rewriters.ExpressionRewriterFlags;
import org.benf.cfr.reader.bytecode.analysis.parse.utils.EquivalenceConstraint;
import org.benf.cfr.reader.bytecode.analysis.parse.utils.LValueRewriter;
import org.benf.cfr.reader.bytecode.analysis.parse.utils.LValueUsageCollector;
import org.benf.cfr.reader.bytecode.analysis.parse.utils.SSAIdentifiers;
import org.benf.cfr.reader.bytecode.analysis.types.discovery.InferredJavaType;
import org.benf.cfr.reader.entities.condy.DynamicConstantSymbol;
import org.benf.cfr.reader.entities.constantpool.ConstantPoolEntryDynamicInfo;
import org.benf.cfr.reader.util.output.Dumper;

/*
 * A typed, identity carrying symbol for a CONSTANT_Dynamic_info (condy) entry whose value cannot
 * be statically recovered.
 *
 * The symbol's identity is the owning class plus the raw constant pool index, and its type is
 * the NameAndType field descriptor.  The same entry always resolves to the same
 * DynamicConstantSymbol, so repeated reads and repeated bootstrap arguments share one node
 * instead of being expanded into copies of a pseudo call tree.  Nested condy dependencies are
 * edges in the class level DynamicConstantRegistry, not sub expressions duplicated here.
 *
 * This is deliberately opaque pseudocode: the target class is not loaded, the bootstrap method
 * is never executed, and no attempt is made to invent a runtime value.  The optional legacy
 * content is only retained transiently for driving pre-existing known-bootstrap reductions and
 * takes no part in identity, equivalence, cloning or output.
 */
public class DynamicConstExpression extends AbstractExpression {
    private final DynamicConstantSymbol symbol;
    private final Expression legacyContent;

    public DynamicConstExpression(BytecodeLoc loc, DynamicConstantSymbol symbol) {
        super(loc, new InferredJavaType(symbol.getJavaType(), InferredJavaType.Source.BOOTSTRAP, true));
        this.symbol = symbol;
        this.legacyContent = null;
    }

    public DynamicConstExpression(BytecodeLoc loc, DynamicConstantSymbol symbol, Expression legacyContent) {
        super(loc, new InferredJavaType(symbol.getJavaType(), InferredJavaType.Source.BOOTSTRAP, true));
        this.symbol = symbol;
        this.legacyContent = legacyContent;
    }

    public DynamicConstantSymbol getSymbol() {
        return symbol;
    }

    public ConstantPoolEntryDynamicInfo getConstPoolEntry() {
        return symbol.getDynamicInfo();
    }

    /**
     * Legacy pseudo-invocation used by known bootstrap reduction only; null for production nodes.
     */
    public Expression getContent() {
        return legacyContent;
    }

    @Override
    public BytecodeLoc getCombinedLoc() {
        return getLoc();
    }

    @Override
    public boolean equals(Object o) {
        if (this == o) return true;
        if (!(o instanceof DynamicConstExpression)) return false;
        // Identity is (owning class, raw constant pool index): distinct indices with identical
        // name, descriptor and bootstrap must never compare equal.
        return symbol.equals(((DynamicConstExpression) o).symbol);
    }

    @Override
    public int hashCode() {
        return symbol.hashCode();
    }

    @Override
    public Precedence getPrecedence() {
        return Precedence.WEAKEST;
    }

    @Override
    public Dumper dumpInner(Dumper d) {
        return d.print("/* condy */ ").identifier(symbol.referenceText(), null, false);
    }

    @Override
    public Expression replaceSingleUsageLValues(LValueRewriter lValueRewriter, SSAIdentifiers ssaIdentifiers, StatementContainer statementContainer) {
        return this;
    }

    @Override
    public Expression applyExpressionRewriter(ExpressionRewriter expressionRewriter, SSAIdentifiers ssaIdentifiers, StatementContainer statementContainer, ExpressionRewriterFlags flags) {
        // The symbol is opaque: no inner expression can be rewritten away, so identity and the
        // descriptor-derived type survive every propagation / simplification pass.
        return this;
    }

    @Override
    public Expression applyReverseExpressionRewriter(ExpressionRewriter expressionRewriter, SSAIdentifiers ssaIdentifiers, StatementContainer statementContainer, ExpressionRewriterFlags flags) {
        return this;
    }

    @Override
    public void collectUsedLValues(LValueUsageCollector lValueUsageCollector) {
    }

    @Override
    public boolean equivalentUnder(Object o, EquivalenceConstraint constraint) {
        if (o == this) return true;
        if (!(o instanceof DynamicConstExpression)) return false;
        return symbol.equals(((DynamicConstExpression) o).symbol);
    }

    @Override
    public Expression deepClone(CloneHelper cloneHelper) {
        // Clones deliberately share the one registry symbol: cloning a method must not mint a new
        // identity or duplicate a shared dependency graph.
        return new DynamicConstExpression(getLoc(), symbol);
    }
}
