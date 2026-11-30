# Typed dynamic constant (condy) symbols

When CFR meets a `CONSTANT_Dynamic_info` entry whose value it cannot recover statically, it no
longer expands the entry into a call-shaped pseudo invocation and stringifies nested arguments.
Instead every unresolved use is printed as an explicit, typed **condy symbol**, and a class-level
description block explains where each symbol comes from.  This is intentional pseudocode: target
classes are parsed from bytes but never loaded by a class loader, bootstrap methods are never
executed, and CFR never invents a runtime value.

## Identity and type

A symbol's identity is the owning class together with the **raw constant pool index** of the
`CONSTANT_Dynamic_info` structure:

```
/* condy */ OwnerName#index
```

The symbol's type is taken from the `NameAndType` field descriptor, not from the bootstrap
method's return type.  A constant declared with a primitive or array descriptor keeps that type
even when the bootstrap is declared to return `Object`.  Two distinct constant pool indices are
never merged into one symbol, even if their name, descriptor and bootstrap method are identical.

The same entry always resolves to the same symbol object.  Repeated `ldc` / `ldc_w` / `ldc2_w`
reads and repeated bootstrap argument positions therefore share one node, and nested condy
dependencies remain graph edges instead of being copied into ever growing expression trees.

## Output shape

For a class with two dynamic constants the output looks like:

```java
/*
 * Dynamic constants (pseudocode - bootstrap methods are not executed, values are not resolved):
 * #18 'number' J  ->  long
 *     bootstrap handle: kind=6 (INVOKE_STATIC) CondySample.leaf(Ljava/lang/invoke/MethodHandles$Lookup;Ljava/lang/String;Ljava/lang/Class;)Ljava/lang/Object;
 *     static arguments: none
 * #22 'pair' J  ->  long
 *     bootstrap handle: kind=6 (INVOKE_STATIC) CondySample.outer(Ljava/lang/invoke/MethodHandles$Lookup;Ljava/lang/String;Ljava/lang/Class;JJ)Ljava/lang/Object;
 *     static arguments (ordered):
 *       [0] condy CondySample#18
 *       [1] condy CondySample#18
 */
public class CondySample {
    public static long number() {
        return /* condy */ CondySample#18;
    }

    public static long pair() {
        return /* condy */ CondySample#22;
    }
}
```

The description block lists, in raw constant pool index order:

* the constant name and field descriptor, followed by the decoded Java type;
* the bootstrap method handle reference kind (1..9, with its symbolic name), owner, member name
  and full descriptor;
* the ordered static arguments, with nested condy arguments shown as `condy OwnerName#index`
  cross references.

Usage sites and the description carry the same `OwnerName#index` label, so they locate each
other directly.  No static initializer or any other code that would resolve a constant is
generated.

## How the production expression behaves

`DynamicConstExpression` is the production expression node that carries the shared
`DynamicConstantSymbol`.  Its inferred Java type is locked to the descriptor-derived type, so the
type survives cloning, expression equivalence checks, local variable propagation and every other
rewriter pass.  Its identity is `(owning class, constant pool index)`: clones deliberately share
the same symbol rather than duplicating it.

## Bootstrap arguments and StringConcatFactory

Condy symbols used as invokedynamic bootstrap arguments are preserved on both the fixed-argument
and varargs paths, keeping their original positions and order.  `StringConcatFactory` rewrites
only run when every recipe constant and dynamic operand is statically known.  If any operand is a
condy symbol, the original `makeConcat` / `makeConcatWithConstants` invocation and its argument
order are retained; the symbol's printed text is never treated as a string value.

Pre-existing reductions for known bootstraps (for example `java.lang.invoke.ConstantBootstraps`)
continue to run when their inputs are concrete.  When a reduction cannot be modelled, CFR now
fails safe to the typed symbol rather than throwing or flattening the value into a string.
Classes without dynamic constants, including ordinary lambdas and string concatenations, keep
their existing, fully sugared output.

## Small Java example

A source that produces dynamic constants (Java 11+) conceptually looks like:

```java
import java.lang.invoke.MethodHandles;

public class CondyDemo {
    static Object leaf(MethodHandles.Lookup lookup, String name, Class<?> type) {
        return 1L;
    }

    // At bytecode level the ldc here references a CONSTANT_Dynamic_info whose descriptor is J,
    // so CFR prints:  return /* condy */ CondyDemo#<index>;
    static long number() {
        return (long) leaf(MethodHandles.lookup(), "number", long.class);
    }
}
```

Only the Java standard library and CFR's production entry points (`Main` and `CfrDriver`) are
involved; nothing in this path defines the target class or runs a bootstrap.
