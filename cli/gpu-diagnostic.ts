export type GpuDriver = 'auto' | 'vulkan' | 'opengl';

export function gpuDriver(value: string | undefined): GpuDriver {
  if (value === undefined || value === 'auto') return 'auto';
  if (value === 'vulkan' || value === 'opengl') return value;
  throw Error('expected --gpu-backend auto, vulkan or opengl');
}

// The report comes from the process that owns the device, not OS adapter enumeration.
// Drivers may write unrelated diagnostics to stderr; never infer selection from those.
export function rendererReport(text: string, requested: GpuDriver) {
  const fields = new Map<string,string>();
  for (const line of text.split(/\r?\n/)) {
    const match = /^(backend|interface|vendor|renderer|version|known_software|fallback_reason)=(.*)$/.exec(line);
    if (!match) continue;
    if (fields.has(match[1])) throw Error(`ambiguous native renderer report: ${match[1]}`);
    fields.set(match[1], match[2]);
  }
  const backend = fields.get('backend'), device = fields.get('renderer'), reason = fields.get('fallback_reason');
  if (fields.size !== 7 || !device || !fields.get('interface') || !fields.get('version') ||
      (backend !== 'vulkan' && backend !== 'opengl') || fields.get('known_software') !== 'no') {
    throw Error('missing or invalid native hardware renderer report; use matching CLI and native renderer');
  }
  if ((requested !== 'auto' && requested !== backend) || (backend === 'opengl' && requested === 'auto' ? !['vulkan_platform_unavailable','vulkan_no_hardware','vulkan_capability_unavailable'].includes(reason!) : reason !== '')) {
    throw Error('selected native GPU driver conflicts with request or fallback policy');
  }
  return {backend,device,interface:fields.get('interface'),vendor:fields.get('vendor'),version:fields.get('version'),software:false,...(reason ? {fallbackReason:reason} : {})};
}
