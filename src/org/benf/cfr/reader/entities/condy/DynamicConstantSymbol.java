package org.benf.cfr.reader.entities.condy;

import org.benf.cfr.reader.bytecode.analysis.types.JavaTypeInstance;
import org.benf.cfr.reader.entities.ClassFile;
import org.benf.cfr.reader.entities.bootstrap.MethodHandleBehaviour;
import org.benf.cfr.reader.entities.constantpool.ConstantPoolEntryDynamicInfo;

/**
 * Identity of a single CONSTANT_Dynamic_info entry.
 * <p/>
 * The identity of a dynamic constant symbol is the owning class together with the raw
 * constant pool index of the CONSTANT_Dynamic_info structure.  Two distinct indices are never
 * merged into one symbol, even if their name, descriptor and bootstrap method are identical.
 * <p/>
 * The symbol's type is taken from the NameAndType descriptor, so a constant declared with a
 * primitive or array descriptor keeps that type even when the bootstrap method declares an
 * Object return type.  Symbols are immutable and shared: every read of the same constant pool
 * entry (ldc / ldc_w / ldc2_w, or repeated bootstrap arguments) refers to the same instance,
 * which keeps nested dependency graphs as graphs rather than expanding expression trees.
 */
public class DynamicConstantSymbol {
    private final ClassFile owner;
    private final int index;
    private final ConstantPoolEntryDynamicInfo dynamicInfo;
    private final String name;
    private final String descriptor;
    private final JavaTypeInstance javaType;
    private final int bootstrapMethodAttrIndex;
    private final MethodHandleBehaviour bootstrapHandleKind;
    private final String bootstrapOwner;
    private final String bootstrapMemberName;
    private final String bootstrapDescriptor;

    DynamicConstantSymbol(ClassFile owner,
                          int index,
                          ConstantPoolEntryDynamicInfo dynamicInfo,
                          String name,
                          String descriptor,
                          JavaTypeInstance javaType,
                          int bootstrapMethodAttrIndex,
                          MethodHandleBehaviour bootstrapHandleKind,
                          String bootstrapOwner,
                          String bootstrapMemberName,
                          String bootstrapDescriptor) {
        this.owner = owner;
        this.index = index;
        this.dynamicInfo = dynamicInfo;
        this.name = name;
        this.descriptor = descriptor;
        this.javaType = javaType;
        this.bootstrapMethodAttrIndex = bootstrapMethodAttrIndex;
        this.bootstrapHandleKind = bootstrapHandleKind;
        this.bootstrapOwner = bootstrapOwner;
        this.bootstrapMemberName = bootstrapMemberName;
        this.bootstrapDescriptor = bootstrapDescriptor;
    }

    public ClassFile getOwner() {
        return owner;
    }

    public int getIndex() {
        return index;
    }

    public ConstantPoolEntryDynamicInfo getDynamicInfo() {
        return dynamicInfo;
    }

    public String getName() {
        return name;
    }

    public String getDescriptor() {
        return descriptor;
    }

    public JavaTypeInstance getJavaType() {
        return javaType;
    }

    public int getBootstrapMethodAttrIndex() {
        return bootstrapMethodAttrIndex;
    }

    public MethodHandleBehaviour getBootstrapHandleKind() {
        return bootstrapHandleKind;
    }

    public String getBootstrapOwner() {
        return bootstrapOwner;
    }

    public String getBootstrapMemberName() {
        return bootstrapMemberName;
    }

    public String getBootstrapDescriptor() {
        return bootstrapDescriptor;
    }

    public String getOwnerName() {
        return owner.getClassType().getRawName();
    }

    /**
     * The short, stable label used at every usage site and in the class level description,
     * so the two can be cross referenced by constant pool index.
     */
    public String referenceText() {
        return getOwnerName() + "#" + index;
    }

    @Override
    public boolean equals(Object o) {
        if (this == o) return true;
        if (!(o instanceof DynamicConstantSymbol)) return false;
        DynamicConstantSymbol other = (DynamicConstantSymbol) o;
        return index == other.index && owner.getConstantPool() == other.owner.getConstantPool();
    }

    @Override
    public int hashCode() {
        return 31 * System.identityHashCode(owner.getConstantPool()) + index;
    }

    @Override
    public String toString() {
        return "condy " + referenceText() + " " + name + ":" + descriptor;
    }
}
