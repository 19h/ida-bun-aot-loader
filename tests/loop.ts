// gua1, https://github.com/19h/ida-bun-aot-loader/issues/1
const words: string[] = process.argv.slice(2);
function count(list: string[]): number {
  let n = 0;
  for (let round = 0; round < 1000; round++)
    for (const word of list) {
      if (word === "marmalade") n += 1;
      else if (word === "gooseberry") n += 2;
      else if (word === "elderflower") n += 3;
    }
  return n;
}
function label(n: number): string {
  let out = "";
  for (let i = 0; i < n; i++) out += i % 2 ? "odd number " : "even number ";
  return out;
}
class Jar { name = "unlabelled jar"; kind: string; constructor(kind: string) { this.kind = kind; } show(): string { return this.name + " of " + this.kind; } }
const jars: Jar[] = [];
for (let i = 0; i < 50; i++) jars.push(new Jar(i % 3 ? "plum compote" : "quince jelly"));
console.log(count(words), label(words.length), jars.map(j => j.show()).join(", ").length);
