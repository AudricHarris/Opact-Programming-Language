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

## 4. Methods

Methods are declared inside the struct body. They use `this` to reach the
receiver. `this` is a mutable reference to the struct.

```
struct Counter {
    i32 value;
    fn Increment() {
        this.value = this.value + 1;
    }
    fn Get() -> i32 {
        return this.value;
    }
}

Counter c = Counter{ 0 };
c.Increment();
Println("{c.Get()}");
```

Rules:
- A method takes `this` automatically. Do not write `this` in the parameter list.
- Call syntax is `value.Method(args)`. The dot has one job: member access.
- Methods on generic structs use the struct type parameters:
  ```
  struct Box<T> {
      T value;
      fn Get() -> T { return this.value; }
  }
  ```
- The compiler mangles the method to `StructName$MethodName` (and
  `StructName$TypeKey$MethodName` for generic structs).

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
