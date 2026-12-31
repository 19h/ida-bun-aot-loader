// Calls of native functions: the pseudocode has to show what they are given. The first one gets -200.
function difference(a: number, b: number): number {
  return a * b - 242;
}

function report(value: string | undefined): void {
  console.error("bad quince", value);
}

console.log(difference(6, 7));
report(process.argv[2]);
console.log("ripe medlar", 2.5, true);
