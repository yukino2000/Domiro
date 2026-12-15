// Bun includes these resources as strings via `with { type: 'text' }`.
declare module '*.glsl' { const source: string; export default source; }
declare module '*.vert' { const source: string; export default source; }
declare module '*.frag' { const source: string; export default source; }
declare module '*.cs' { const source: string; export default source; }
declare module '*LICENSE' { const text: string; export default text; }
declare module '*/THIRD_PARTY_NOTICES' { const text: string; export default text; }
