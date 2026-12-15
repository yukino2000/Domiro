import { copyFileSync, existsSync, mkdirSync } from 'node:fs';
import { dirname, join, resolve } from 'node:path';
import { parseArgs } from 'node:util';

const root=resolve(import.meta.dir,'..');
const win=process.platform==='win32';
const { values, positionals } = parseArgs({
  allowPositionals: true,
  options: { 'cef-root': {type:'string'}, 'install-prefix': {type:'string'}, help: {type:'boolean'} },
});
if (values.help) {
  console.log('usage: bun scripts/build-native.ts [--cef-root <sdk>] [--install-prefix <dir>] [component ...]');
  console.log('js-host builds QuickJS; web-host adds the stock Windows or Linux x64 CEF helper (set --cef-root or CEF_ROOT).');
  console.log('Engine targets install to dist/<component> unless --install-prefix is supplied. Linux web-host includes CEF assets; stage Windows assets separately.');
  process.exit(0);
}
// The raw triangle/debug renderer is a developer target: request `runtime` explicitly.
const defaultComponents = ['runtime-host', 'animation', 'runtime-actions', 'dynamics', 'native-behavior', 'player'];
const components = positionals.length ? positionals : defaultComponents;
const engineTargets = components.filter(name=>name==='js-host'||name==='web-host');
const web = components.includes('web-host');
const cefRoot = values['cef-root'] ?? process.env.CEF_ROOT;
if (web && !win && !(process.platform === 'linux' && process.arch === 'x64')) {
  throw Error('web-host requires Windows x64 or Linux x64 and a stock CEF binary SDK.');
}
if (web && !cefRoot) throw Error('Set --cef-root or CEF_ROOT to the stock CEF binary SDK.');
if (values['cef-root'] !== undefined && !web) throw Error('--cef-root requires web-host.');
if (values['install-prefix'] !== undefined && (engineTargets.length !== 1 || !values['install-prefix'])) {
  throw Error('--install-prefix requires a directory and exactly one js-host or web-host target.');
}
const suffix=win?'.exe':'';
let cmake=Bun.which('cmake');
if(!cmake && win) {
  const vswhere=join(process.env['ProgramFiles(x86)']??'C:/Program Files (x86)','Microsoft Visual Studio/Installer/vswhere.exe');
  if(existsSync(vswhere)) {
    const vs=Bun.spawnSync([vswhere,'-latest','-products','*','-requires','Microsoft.VisualStudio.Component.VC.Tools.x86.x64','-property','installationPath']);
    const path=join(vs.stdout.toString().trim(),'Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin/cmake.exe');
    if(existsSync(path)) cmake=path;
  }
}
if (!cmake) throw Error('A CMake development environment is required to build Domiro itself.');
const ctest=join(dirname(cmake),'ctest'+suffix);
function run(argv:string[]) {
  const child=Bun.spawnSync(argv,{cwd:root,stdout:'inherit',stderr:'inherit'});
  if(child.exitCode!==0) throw Error(`${argv[0]} exited with code ${child.exitCode}`);
}
const options:Record<string,{exe?:string;source?:string;kernel?:boolean}>={
  runtime:{exe:'domiro-render'}, 'runtime-host':{exe:'domiro-host'},
  animation:{exe:'domiro-pose'}, 'runtime-actions':{source:'scripts/kernel-tests',kernel:true},
  dynamics:{source:'scripts/kernel-tests',kernel:true},
  'native-behavior':{source:'packaging/sdk',exe:'domiro-native-behavior'},
  'behavior-session':{exe:'domiro-prepare-behavior-cache'},
  'js-host':{source:'js-host'}, 'web-host':{source:'js-host'},
  player:{exe:'domiro-player'},
};
for (const name of components) {
  if(!Object.hasOwn(options,name)) throw Error(`unknown native component: ${name}`);
}
for (const name of components) {
  const item=options[name], build=join(root,'dist','build',name);
  const jsHost = name==='js-host'||name==='web-host';
  run([cmake,'-S',item.source??name,'-B',build,'-DBUILD_TESTING=ON',
    ...(win?['-A','x64']:['-DCMAKE_BUILD_TYPE=Release']),
    ...(item.kernel?[`-DKERNEL=${name}`]:[]),
    ...(jsHost?[`-DDOMIRO_BUILD_WEB_COMPONENT=${name==='web-host'?'ON':'OFF'}`]:[]),
    ...(name==='web-host'?[`-DCEF_ROOT=${resolve(cefRoot!)}`]:[])]);
  run([cmake,'--build',build,'--config','Release',...(name==='behavior-session'?['--target',item.exe!]:[]),'--parallel','4']);
  run([ctest,'--test-dir',build,'-C','Release','--output-on-failure']);
  if(jsHost) {
    const prefix = resolve(values['install-prefix'] ?? join(root,'dist',name));
    run([cmake,'--install',build,'--config','Release','--prefix',prefix]);
  } else if(item.exe) {
    const leaf=item.exe+suffix, binary=[join(build,'Release',leaf),join(build,leaf)].find(existsSync);
    if(!binary) throw Error(`CMake did not produce ${leaf}`);
    mkdirSync(join(root,'dist'),{recursive:true}); copyFileSync(binary,join(root,'dist',leaf));
  }
}
