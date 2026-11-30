package org.benf.cfr.reader.entities.condy;

import org.benf.cfr.reader.bytecode.analysis.types.JavaTypeInstance;
import org.benf.cfr.reader.entities.ClassFile;
import org.benf.cfr.reader.entities.bootstrap.BootstrapMethodInfo;
import org.benf.cfr.reader.entities.constantpool.ConstantPool;
import org.benf.cfr.reader.entities.constantpool.ConstantPoolEntry;
import org.benf.cfr.reader.entities.constantpool.ConstantPoolEntryDynamicInfo;
import org.benf.cfr.reader.entities.constantpool.ConstantPoolEntryMethodRef;
import org.benf.cfr.reader.entities.constantpool.ConstantPoolEntryNameAndType;
import org.benf.cfr.reader.util.ConfusedCFRException;
import org.benf.cfr.reader.util.collections.ListFactory;
import org.benf.cfr.reader.util.output.Dumper;

import java.util.IdentityHashMap;
import java.util.List;
import java.util.Map;

/**
 * Per {@link ClassFile} table of typed symbols for CONSTANT_Dynamic_info constant pool entries.
 * <p/>
 * The registry is the single place where condy identities are minted.  It is built purely by
 * reading the already parsed constant pool and BootstrapMethods attribute: target classes are
 * never loaded and bootstrap methods are never executed.  Each raw constant pool index gets at
 * most one {@link DynamicConstantSymbol}, which is shared by every usage (ldc / ldc_w / ldc2_w
 * and every bootstrap argument position), so nested dependencies remain graph edges rather than
 * duplicated subtrees.
 */
public class DynamicConstantRegistry {

    /**
     * One ordered static bootstrap argument.  A condy argument is represented by the symbol it
     * points back to; any other constant pool entry is retained verbatim.
     */
    public static class Argument {
        private final int position;
        private final ConstantPoolEntry entry;
        private final DynamicConstantSymbol nestedSymbol;

        Argument(int position, ConstantPoolEntry entry, DynamicConstantSymbol nestedSymbol) {
            this.position = position;
            this.entry = entry;
            this.nestedSymbol = nestedSymbol;
        }

        public int getPosition() {
            return position;
        }

        public ConstantPoolEntry getEntry() {
            return entry;
        }

        public boolean isNestedDynamicConstant() {
            return nestedSymbol != null;
        }

        public DynamicConstantSymbol getNestedSymbol() {
            return nestedSymbol;
        }

        public void dump(Dumper d) {
            if (nestedSymbol != null) {
                d.print("condy ").print(nestedSymbol.referenceText());
            } else {
                entry.dump(d);
            }
        }
    }

    private final ClassFile owner;
    private final Map<ConstantPoolEntryDynamicInfo, DynamicConstantSymbol> symbolsByEntry =
            new IdentityHashMap<ConstantPoolEntryDynamicInfo, DynamicConstantSymbol>();
    private final List<DynamicConstantSymbol> symbolsInIndexOrder = ListFactory.newList();
    private final Map<DynamicConstantSymbol, List<Argument>> argumentCache =
            new IdentityHashMap<DynamicConstantSymbol, List<Argument>>();

    public DynamicConstantRegistry(ClassFile owner) {
        this.owner = owner;
        build();
    }

    private void build() {
        ConstantPool cp = owner.getConstantPool();
        // Constant pool indices are 1 based; the parsed entry list additionally contains a null
        // slot after each long/double, so the list position is still the raw index.
        for (int index = 1; index <= cp.getEntryCount(); index++) {
            ConstantPoolEntry entry;
            try {
                entry = cp.getEntry(index);
            } catch (ConfusedCFRException ignore) {
                continue;
            }
            if (!(entry instanceof ConstantPoolEntryDynamicInfo)) continue;
            ConstantPoolEntryDynamicInfo dynamicInfo = (ConstantPoolEntryDynamicInfo) entry;
            symbolsByEntry.put(dynamicInfo, createSymbol(index, dynamicInfo));
        }
    }

    private DynamicConstantSymbol createSymbol(int index, ConstantPoolEntryDynamicInfo dynamicInfo) {
        ConstantPool cp = owner.getConstantPool();
        ConstantPoolEntryNameAndType nameAndType = dynamicInfo.getNameAndTypeEntry();
        String name = nameAndType.getName().getValue();
        String descriptor = nameAndType.getDescriptor().getValue();
        // The symbol's type is the NameAndType field descriptor.  This is deliberately not the
        // bootstrap method's (often Object) return type.
        JavaTypeInstance javaType = nameAndType.decodeTypeTok();

        BootstrapMethodInfo bootstrapMethodInfo =
                owner.getBootstrapMethods().getBootStrapMethodInfo(dynamicInfo.getBootstrapMethodAttrIndex());
        ConstantPoolEntryMethodRef methodRef = bootstrapMethodInfo.getConstantPoolEntryMethodRef();
        String bootstrapOwner = methodRef.getClassEntry().getTypeInstance().getRawName();
        String bootstrapMemberName = methodRef.getName();
        String bootstrapDescriptor = methodRef.getNameAndTypeEntry().getDescriptor().getValue();

        DynamicConstantSymbol symbol = new DynamicConstantSymbol(
                owner,
                index,
                dynamicInfo,
                name,
                descriptor,
                javaType,
                dynamicInfo.getBootstrapMethodAttrIndex(),
                bootstrapMethodInfo.getMethodHandleBehaviour(),
                bootstrapOwner,
                bootstrapMemberName,
                bootstrapDescriptor);
        symbolsInIndexOrder.add(symbol);
        return symbol;
    }

    public boolean hasDynamicConstants() {
        return !symbolsInIndexOrder.isEmpty();
    }

    public DynamicConstantSymbol getSymbol(ConstantPoolEntryDynamicInfo dynamicInfo) {
        DynamicConstantSymbol symbol = symbolsByEntry.get(dynamicInfo);
        if (symbol == null) {
            throw new ConfusedCFRException("Unknown dynamic constant " + dynamicInfo);
        }
        return symbol;
    }

    public List<DynamicConstantSymbol> getSymbolsInIndexOrder() {
        return symbolsInIndexOrder;
    }

    /**
     * Ordered static bootstrap arguments.  Nested condy arguments are resolved to symbols; the
     * same child symbol occurring twice is reported at both argument positions.
     */
    public List<Argument> getStaticArguments(DynamicConstantSymbol symbol) {
        List<Argument> cached = argumentCache.get(symbol);
        if (cached != null) return cached;
        BootstrapMethodInfo bootstrapMethodInfo =
                owner.getBootstrapMethods().getBootStrapMethodInfo(symbol.getBootstrapMethodAttrIndex());
        ConstantPoolEntry[] rawArguments = bootstrapMethodInfo.getBootstrapArguments();
        List<Argument> arguments = ListFactory.newList();
        for (int position = 0; position < rawArguments.length; position++) {
            ConstantPoolEntry entry = rawArguments[position];
            DynamicConstantSymbol nested =
                    entry instanceof ConstantPoolEntryDynamicInfo
                            ? symbolsByEntry.get(entry) : null;
            arguments.add(new Argument(position, entry, nested));
        }
        argumentCache.put(symbol, arguments);
        return arguments;
    }

    /**
     * Class level description, in raw constant pool index order.  Emitted as clearly marked
     * pseudocode: it never generates code that would actively resolve the constants.
     */
    public Dumper dumpDescription(Dumper d) {
        if (symbolsInIndexOrder.isEmpty()) return d;
        d.beginBlockComment(false);
        d.print("Dynamic constants (pseudocode - bootstrap methods are not executed, values are not resolved):").newln();
        for (DynamicConstantSymbol symbol : symbolsInIndexOrder) {
            d.print("#" + symbol.getIndex()
                    + " '" + symbol.getName() + "' "
                    + symbol.getDescriptor()
                    + "  ->  " + symbol.getJavaType().getRawName()).newln();
            int handleKind = symbol.getBootstrapHandleKind().ordinal() + 1;
            d.print("    bootstrap handle: kind=" + handleKind
                    + " (" + symbol.getBootstrapHandleKind() + ") "
                    + symbol.getBootstrapOwner() + "." + symbol.getBootstrapMemberName()
                    + symbol.getBootstrapDescriptor()).newln();
            List<Argument> arguments = getStaticArguments(symbol);
            if (arguments.isEmpty()) {
                d.print("    static arguments: none").newln();
            } else {
                d.print("    static arguments (ordered):").newln();
                for (Argument argument : arguments) {
                    d.print("      [" + argument.getPosition() + "] ");
                    argument.dump(d);
                    d.newln();
                }
            }
        }
        d.endBlockComment();
        return d;
    }
}
