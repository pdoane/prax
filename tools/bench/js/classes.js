// Classes: a hierarchy whose methods and getters dispatch on the instance.
class Shape {
    constructor(name) { this.name = name; }
    get area() { return 0; }
    describe() { return this.name.length + this.area; }
}

class Rect extends Shape {
    constructor(w, h) { super('rect'); this.w = w; this.h = h; }
    get area() { return this.w * this.h; }
}

class Square extends Rect {
    constructor(s) { super(s, s); }
    describe() { return super.describe() + 1; }
}

class Circle extends Shape {
    constructor(r) { super('circle'); this.r = r; }
    get area() { return 3 * this.r * this.r; }
}

function run() {
    const shapes = [];
    for (let i = 0; i < 1000; ++i)
        shapes.push(i % 3 === 0 ? new Rect(i % 7, i % 5) : i % 3 === 1 ? new Square(i % 9) : new Circle(i % 4));
    let total = 0;
    for (const shape of shapes)
        total += shape.describe();
    return total;
}

// What run() returns, which js_bench checks before it measures.
var checksum = 17854;
