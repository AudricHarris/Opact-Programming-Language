# Opact Language Rules

This file records the small set of rules for the language itself.
The goal is one name per concept and one operator per job.

## 1. One name per concept

Use the canonical name in new code and in docs.

| Concept | Canonical name | Old spelling |
| --- | --- | --- |
| 32-bit signed integer | `i32` | `int` |
| 32-bit unsigned integer | `u32` | `uint` |
| 64-bit float | `f64` | `float` |
| Access a struct field or method | `.` | - |
| Access an enum variant | `::` | - |
| Pattern match | `match` | `switch` (legacy, lowered to `match`) |
| Immutable / mutable reference | `&Type` / `&mut Type` | - |
| Public item | `public` | - |

Rules:
- Do not add a second name for an existing type. Add a rule here first.
- Do not add a second operator for an existing job.
- `int`, `uint`, and `float` stay accepted for old code, but new code uses
  `i32`, `u32`, and `f64`.

## 2. One operator per job

| Operator | Meaning |
| --- | --- |
| `.` | Member access: `value.field` and `value.Method(args)` |
| `::` | Enum variant access: `Height::Grass`, `Result::Ok(value)` |
| `&` / `&mut` | Borrow as immutable / mutable reference |
| `=>` | Match arm arrow (guard uses `if`) |
| `->` | Return type of a function |
| `:` | Type in a declaration and separator in a for-each loop |
| `=` | Assignment only (not equality) |
| `==` | Equality comparison |

## 3. Pattern matching

`match` is the only pattern construct.

Value patterns:
```
match (x) {
    0 => Println("zero"),
    1 => Println("one"),
    _ => Println("other"),
}
```

Enum patterns:
```
match (height) {
    Height::Grass => Println("grass"),
    Height::Water => Println("water"),
    _ => Println("other"),
}
```

Rules:
- Value patterns accept integer, float, char, string, and bool literals.
  A leading `-` is part of the literal.
- Enum patterns use `Variant` or `Enum::Variant`, with optional bindings:
  `IsHuman(age) if age >= 18 => ...`.
- Arms use `=>`. An optional comma separates arms.
- `switch (x) { case 1: ... }` is legacy syntax. The parser lowers it to
  `match`, so the AST has one pattern node.

## 4. Methods, `self` and `mut`

Methods are declared inside the struct body. They use `self` to reach the
receiver.

```
struct Counter {
    i32 value;
    mut fn Increment() {
        self.value = self.value + 1;
    }
    fn Get() -> i32 {
        return self.value;
    }
}

Counter c = Counter{ 0 };
c.Increment();
Println("{c.Get()}");
```

Rules:
- `fn` methods read `self`. They cannot change fields of `self`.
- `mut fn` methods can change fields of `self`.
- In a struct, trait or impl body, the keyword `fn` is optional for methods.
  `public getHeight() -> T { ... }` and `mut public Up(T h) { ... }` are
  valid. `public` and `mut` can come in either order.
- Write `self` in a parameter list only to be explicit: `mut fn Set(self, i32 v)`.
  Otherwise `self` is added automatically. The old name `this` still works.
- A `const` variable can call only non-`mut` methods. A `&Type` reference
  also can call only non-`mut` methods.
- Call syntax is `value.Method(args)`. The dot has one job: member access.
- Methods on generic structs use the struct type parameters:
  ```
  struct Box<T> {
      T value;
      fn Get() -> T { return self.value; }
  }
  ```
- The compiler mangles the method to `StructName$MethodName` (and
  `StructName$TypeKey$MethodName` for generic structs).

## 4b. Visibility

Fields and methods can use `public` or `private`. They are public by default.
A private field or method can be used only inside methods of its own struct.

```
struct Box {
    private i32 hidden;
    public i32 shown;
}
```

Expressions inside `Printf`/`Println("{...}")` format strings are type checked
in the current scope. The same rules apply to them as to normal expressions:
type checks, visibility, `const`, and `mut` method rules. Errors point at the
`Printf`/`Println` call.

## 4c. Default field values and struct literals

A field can have a default value. Trailing fields can be omitted in a
structure literal.

```
struct Health {
    f32 value = 100.0;
    f32 max = 100.0;
}
Health h = Health{}; // value = 100.0, max = 100.0
```

For a struct-typed field, `{ ... }` is a struct literal for that field type:
`Vec3 scale = {1.0, 1.0, 1.0};`.

## 4d. `type` contracts

`type Name { fields }` declares required fields. `struct Name : TypeName`
checks that the struct has those fields with the same types.

```
type Object {
    Vec3 position;
    Vec3 rotation;
}
struct Player : Object { ... }
```

## 4e. Traits and `impl`

`trait` declares method signatures. `impl Type : Trait { ... }` adds the
methods to the type and checks them against the trait.

```
trait Updatable {
    mut fn Update(f32 dt);
}
impl Player : Updatable {
    mut fn Update(f32 dt) { self.position.x += self.speed * dt; }
}
```

Generic types also work in `impl`:
```
impl Box<T> : Updatable {
    mut fn Move(&Box other) -> void { ... }
}
```

Rules:
- `impl Box<T> : Trait` adds the methods to every `Box<T>`. Inside the
  block, `Box` means `Box<T>`.
- A `mut fn` signature means the method has a mutable `self`.
- Do not write a typed `self` parameter such as `&mut Self self`. Use
  `mut fn` for a mutable method and `fn` for a read-only method.
- The `mut` state of the trait method and the impl method must match.
- Parameter types and the return type must match, with `Self` replaced by the
  type name.
- Method parameters can be any type, including the struct itself and
  references such as `&Box other`.

## 4f. `embed`

`embed X;` copies the fields and methods of struct `X` into this struct.
Structure literals read the copied fields at the point of the `embed`
declaration.

```
struct Player {
    private embed Transform;
    private embed Xp as { val -> public xpValue };
}
```

Rules:
- `public` or `private` before `embed` sets the visibility of all copied
  members. Without it, each member keeps its own visibility.
- `as { old -> [public|private] new }` renames a field or method and can
  override its visibility.
- `self.old` in copied methods is rewritten to `self.new`.

## 4g. Other keywords

- `class` is an alias for `struct`. It has the same rules and no extra rules.
- `const` on a local variable makes it read-only. Syntax:
  `const Type name = value;`.
- `type`, `trait`, `impl`, `embed` and `class` are keywords now. Do not use
  them as names.

## 5. Generic calls and inference

Generic functions take type arguments in angle brackets:
`PrintType<i32>(5)`.

The compiler infers the type arguments from the actual arguments when it can:
```
fn Echo<T>(T value) -> T { return value; }
Echo(5);       // T inferred as i32
Echo("hi");    // T inferred as str
```

Rules:
- Explicit type arguments always work.
- Inference uses the declared parameter types of the generic function.
  A type parameter is bound by matching a parameter type such as `T` or
  `Map<T>` with the argument type.
- If a type parameter does not appear in any parameter (for example
  `fn Make<T>() -> T`), inference fails. Pass the type arguments explicitly.
- Inference stores the result in the AST. The code generator uses the same
  type arguments, so type checking and code generation agree.
