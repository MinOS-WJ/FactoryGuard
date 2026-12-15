export interface User {
  id: string
  username: string
  displayName: string
  isRoot: boolean
  mustChangePassword?: boolean
}

export interface AuthContext {
  user: User
  permissions: string[]
  siteIds: string[]
  authzVersion: number
  csrfToken?: string
  expiresAt?: string
}

export interface Channel {
  id: string
  name: string
  code: string
  status: string
  siteId: string
  siteName: string
  deviceName: string
  sourceRef?: string
}

export interface ManagedChannel {
  id: string
  code: string
  name: string
  status: string
  sourceRef?: string
}

export interface ManagedDevice {
  id: string
  name: string
  protocol: string
  healthStatus: string
  externalId: string
  manufacturer: string
  model: string
  address: string
  port: number
  areaId: string
  areaName: string
  siteId: string
  siteName: string
  createdAt: string
  updatedAt: string
  channels: ManagedChannel[]
  channelCount: number
  onlineChannelCount: number
}

export interface DiscoveredDevice {
  externalId: string
  name: string
  protocol: string
  manufacturer: string
  model: string
  address: string
  port: number
  sourceRef: string
  channelName?: string
  channelCode?: string
  managed: boolean
  managedDeviceId?: string
}

export interface Evidence {
  id: string
  status: string
  sha256: string
  fileSize: number
  durationMs: number
  coverageRatio: number
  createdAt: string
  updatedAt: string
}

export interface Incident {
  id: string
  incidentNo: string
  title: string
  description?: string
  status: string
  severity: string
  assigneeUserId?: string
  dueAt?: string
  occurredAt: string
  version: number
  siteId: string
  siteName: string
  channelId: string
  channelName: string
  actions?: Array<Record<string, unknown>>
  evidence?: Evidence[]
}

export interface PermissionDefinition {
  key: string
  module: string
  name: string
  rootOnly: boolean
  management: boolean
}

export interface ManagedUser extends User {
  status: string
  authzVersion: number
  permissions: string[]
  siteIds: string[]
}

export interface AgentFinding {
  findingId: string
  severity: 'low' | 'medium' | 'high' | 'critical'
  type: string
  title: string
  detail: string
  factIds: string[]
}

export interface AgentRecommendation {
  text: string
  factIds: string[]
}

export interface AgentCitation {
  factId: string
  label: string
}

export interface AgentCoverage {
  complete: boolean
  missingSources: string[]
  notes: string[]
}

export type AgentDialogueIntent =
  | 'SITUATION_SUMMARY'
  | 'OPEN_INCIDENTS'
  | 'DEVICE_HEALTH'
  | 'MEDIA_HEALTH'
  | 'EVIDENCE_STATUS'
  | 'UNKNOWN'

export interface AgentDialogue {
  schemaVersion: 'agent-dialogue/v1'
  snapshotId: string
  intent: AgentDialogueIntent
  answer: string
  facts: Array<Record<string, unknown>>
  citations: AgentCitation[]
  coverage: AgentCoverage
  generatedBy: 'rules'
  disclosure: string
}

export interface AgentReportListItem {
  id: string
  siteId: string
  snapshotId: string
  reportType: string
  riskLevel: 'low' | 'medium' | 'high' | 'critical'
  summary: string
  generatedBy: 'llm' | 'rules'
  publishedAt: string
}

export interface AgentReport {
  id: string
  runId: string
  siteId: string
  snapshotId: string
  reportType: string
  riskLevel: 'low' | 'medium' | 'high' | 'critical'
  summary: string
  findings: AgentFinding[]
  recommendations: AgentRecommendation[]
  citations: AgentCitation[]
  generatedBy: 'llm' | 'rules'
  coverage?: AgentCoverage
  status: string
  publishedAt: string
}

export interface AgentProviderConfig {
  configured: boolean
  providerMode?: 'responses' | 'chat_completions'
  baseUrl?: string
  model?: string
  timeoutSeconds?: number
  maxOutputTokens?: number
  enabled?: boolean
  hasApiKey?: boolean
}

export interface AgentProviderTestResult {
  ok: boolean
  providerMode: string
  model: string
  statusCode: number
  outputBytes: number
}

export interface RuntimeModule {
  module?: string
  name?: string
  running?: boolean
  status: string
  pid?: number
  version?: string
  last_error?: string | null
}

export interface OpsAlert {
  id: string
  siteId: string
  alertKey: string
  severity: string
  status: string
  message: string
  startedAt: string
  acknowledgedAt?: string | null
  acknowledgedBy?: string | null
}

export interface OpsStatus {
  status: string
  sampledAt: string
  host?: {
    cpuPercent: number
    memoryPercent: number
    memoryUsedBytes: number
    diskFreeBytes: number
    diskTotalBytes: number
    handleCount: number
    processId: number
  }
  modules: RuntimeModule[]
  summary: { onlineModules: number; activeAlerts: number }
}
