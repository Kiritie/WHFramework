import { readFile } from "node:fs/promises";
import { createRequire } from "node:module";
import { resolve } from "node:path";
import { pathToFileURL } from "node:url";

const [packageDirectory, input, output] = process.argv.slice(2);
const requirePackage = createRequire(resolve(packageDirectory, "package.json"));
const load = (name) => import(pathToFileURL(requirePackage.resolve(name)));
const [{ NodeIO }, { ALL_EXTENSIONS }, { dequantize }, { MeshoptDecoder }] = await Promise.all([
  load("@gltf-transform/core"),
  load("@gltf-transform/extensions"),
  load("@gltf-transform/functions"),
  load("meshoptimizer"),
]);

await MeshoptDecoder.ready;
const io = new NodeIO()
  .registerExtensions(ALL_EXTENSIONS)
  .registerDependencies({ "meshopt.decoder": MeshoptDecoder });
const document = await io.readBinary(new Uint8Array(await readFile(input)));
const root = document.getRoot();
for (const extension of root.listExtensionsUsed()) {
  if (extension.extensionName === "EXT_meshopt_compression") {
    extension.dispose();
  }
}
await document.transform(dequantize());
await io.write(output, document);
