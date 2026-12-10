import { pathToFileURL } from 'node:url';
import { resolve } from 'node:path';

const directory = resolve(process.argv[2] ?? 'build/formats-web');
for (const test of ['format', 'async']) {
  const { default: createModule } = await import(pathToFileURL(resolve(directory, `archive_web_${test}.mjs`)));
  const module = await createModule({
    noInitialRun: true,
    huxeruiStorageKey: 'lib-archive-node-tests',
    preRun: [(module) => {
      // Node tests use temporary memory storage; browsers use the SDK's normal IndexedDB mount.
      module.FS.filesystems.IDBFS.syncfs = (_mount, _populate, complete) => complete(null);
    }],
  });
  module.FS.mkdir('/test');
  const status = module.callMain(['/test']);
  if (status) throw new Error(`${test} tests exited with ${status}`);
}
