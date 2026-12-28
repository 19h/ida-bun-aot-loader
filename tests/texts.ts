// gua1, https://github.com/19h/ida-bun-aot-loader/issues/1
const name: string = process.argv[2] ?? "walrus";
const table: Record<string, string> = { alpha: "first marmalade", beta: "second marmalade", gamma: "third marmalade" };
function pick(key: string): string {
  if (key === "walrus") return "the walrus was picked";
  if (key === "heron") return "the heron was picked";
  return table[key] ?? "nothing was picked";
}
function describe(animal: string): string {
  switch (animal) {
    case "walrus": return "large and slow " + animal;
    case "heron": return "tall and thin " + animal;
    default: throw new Error("unknown animal: " + animal);
  }
}
function long(): string {
  return "This sentence is longer than one hundred and twenty-seven characters, so that its length does not fit in seven bits; it goes on for a while to be sure of that.";
}
function snowman(): string { return "a snowman \u2603 and a comet \u2604"; }
console.log(`hello ${name}`);
console.log(pick(name));
try { console.log(describe(name)); } catch (e) { console.error("could not describe it", (e as Error).message); }
if (process.argv.length > 3) console.log(long(), snowman());
export { pick, describe };
