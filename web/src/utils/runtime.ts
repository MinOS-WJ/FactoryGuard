const MODULE_LABELS: Record<string, string> = {
  'factoryguard-supervisor': '进程守护',
  'fg-core': '网关核心',
  'fg-data': '数据服务',
  'fg-ops': '运维服务',
  'fg-discovery': '数据源发现',
  'fg-media': '媒体服务',
  'fg-egress': '外联服务',
  'fg-agent': 'Agent 服务',
}

const RESTARTABLE_MODULES = new Set(['fg-data', 'fg-discovery', 'fg-media', 'fg-ops', 'fg-egress', 'fg-agent'])

export function moduleLabel(name: string): string {
  return MODULE_LABELS[name] || name
}

export function moduleStatusLabel(status: string): string {
  return ({ READY: '正常', DEGRADED: '降级', FAILED: '异常', UNAVAILABLE: '不可用', UNKNOWN: '未知' } as Record<string, string>)[status] || status
}

export function moduleStatusType(status: string): 'success' | 'warning' | 'danger' | 'info' {
  if (status === 'READY') return 'success'
  if (status === 'DEGRADED') return 'warning'
  if (status === 'UNKNOWN') return 'info'
  return 'danger'
}

export function isModuleReady(status: string): boolean {
  return status === 'READY'
}

export function isRestartableModule(name: string): boolean {
  return RESTARTABLE_MODULES.has(name)
}
