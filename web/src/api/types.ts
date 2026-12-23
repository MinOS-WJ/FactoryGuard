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

export interface Site {
  id: string
  name: string
  status: string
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
  mustChangePassword?: boolean
  createdAt?: string
  updatedAt?: string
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

export interface AgentDegradation {
  code: string
  message: string
}

export interface AgentDialogue {
  schemaVersion: 'agent-dialogue/v2'
  snapshotId: string
  answer: string
  facts: Array<Record<string, unknown>>
  citations: AgentCitation[]
  coverage: AgentCoverage
  generatedBy: 'llm' | 'rules'
  disclosure: string
  degradation?: AgentDegradation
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

export interface TopologyNode {
  id: string
  siteId: string
  areaId: string
  nodeKind: string
  refType: string
  refId: string
  displayName: string
  protocol: string
  previewMode: string
  status: string
  remark: string
  metadata: Record<string, unknown>
  layoutX: number | null
  layoutY: number | null
  createdAt?: string
  updatedAt?: string
}

export interface TopologyEdge {
  id: string
  siteId: string
  sourceNodeId: string
  targetNodeId: string
  relationType: string
  direction: string
  remark: string
  createdBy?: string
  createdAt?: string
  updatedAt?: string
}

export interface TopologyScenario {
  id: string
  siteId: string
  areaId: string
  name: string
  remark: string
  color: string
  status: string
  nodeIds: string[]
  internalEdgeIds?: string[]
  boundaryEdgeIds?: string[]
  linkedScenarioIds?: string[]
  createdAt?: string
  updatedAt?: string
}

export interface ScenarioLink {
  id: string
  siteId: string
  sourceScenarioId: string
  targetScenarioId: string
  relationType: string
  direction: string
  remark: string
}

export interface TopologyGraph {
  nodes: TopologyNode[]
  edges: TopologyEdge[]
  scenarios: TopologyScenario[]
  scenarioLinks: ScenarioLink[]
  generatedAt: string
  stats: { nodes: number; edges: number; scenarios: number }
}

export interface TopologyPreviewEdge {
  edgeId: string
  peerNodeId: string
  peerName: string
  relationType: string
  direction: string
  remark: string
}

export interface TopologyPreviewScenario {
  scenarioId: string
  name: string
  remark: string
  color: string
}

export interface TopologyTelemetryPoint {
  id: string
  code: string
  displayName: string
  dataType: string
  unit: string
  latest?: { value: unknown; observedAt: string; quality: string }
}

export interface TelemetrySource {
  sourceId: string
  sourceType: string
  sourceTypeVersion: number
  displayName: string
  siteId: string
  siteName: string
  areaId: string
  areaName: string
  enabled: boolean
  points: TopologyTelemetryPoint[]
  health?: Record<string, unknown>
}

export interface TelemetrySample {
  id: string
  sourceId: string
  sourcePointId: string
  pointCode: string
  valueType: string
  numericValue?: number | null
  textValue?: string | null
  booleanValue?: boolean | null
  unit?: string
  quality: string
  observedAt: string
  receivedAt: string
  sequence?: number
}

export interface TopologyPreview {
  node: TopologyNode
  permissions: { video: boolean; telemetry: boolean }
  video: {
    deviceId: string
    name: string
    protocol: string
    status: string
    channelId?: string
    channelCode?: string
    channelName?: string
    channelStatus?: string
  } | null
  telemetry: {
    sourceId: string
    sourceType: string
    sourceTypeVersion: number
    displayName: string
    enabled: boolean
    points: TopologyTelemetryPoint[]
  } | null
  edges: TopologyPreviewEdge[]
  scenarios: TopologyPreviewScenario[]
}

export interface ConnectorType {
  connectorId: string
  protocol: string
  version: string
  displayName: string
  capabilities: string[]
  configSchema: Record<string, unknown>
  pointMappingSchema?: unknown
  runtimeKind: string
  enabled: boolean
}

export interface ConnectorInstance {
  id: string
  connectorId: string
  connectorName: string
  siteId: string
  areaId: string
  sourceId: string
  deviceId: string
  displayName: string
  config: Record<string, unknown>
  pointMapping?: unknown
  status: string
  lastErrorCode: string
  lastSeenAt?: string | null
  createdAt?: string
  updatedAt?: string
}

export interface ConnectorCredential {
  credentialId: string
  credentialType: string
  status: string
  createdAt: string
  updatedAt: string
}

export interface AgentEventBrief {
  id: string
  reportId: string
  eventKey: string
  eventType: string
  siteId: string
  areaId: string
  severity: 'low' | 'medium' | 'high' | 'critical'
  status: string
  title: string
  summary: string
  suggestions: string[]
  citations: AgentCitation[]
  hypotheses: string[]
  createdAt: string
}

export interface SituationEvent {
  seq: number
  siteId: string
  eventType: string
  entityId: string
  severity: string
  reason: string
  payload: Record<string, unknown>
  createdAt: string
}

export interface IncidentAssistSuggestion {
  text: string
  source: 'agent' | 'rules' | string
  factIds?: string[]
}

export interface IncidentAssistHypothesis {
  text: string
  source: 'agent' | 'rules' | string
}

export interface IncidentAssistEvent {
  seq: number
  eventType: string
  entityId: string
  severity: string
  reason: string
  createdAt: string
}

export interface IncidentAssistNode {
  id: string
  displayName: string
  nodeKind: string
  status: string
  relation: string
}

export interface IncidentAssistScenario {
  id: string
  name: string
  remark: string
  color: string
}

export interface IncidentAssist {
  incidentId: string
  siteId: string
  generatedAt: string
  summary: {
    text: string
    source: 'agent_event_brief' | 'agent_report' | 'rules' | string
    generatedBy: 'llm' | 'rules' | string
    reportId: string
    publishedAt: string
    riskLevel: string
  }
  advice: {
    text: string
    source: 'llm' | 'rules' | string
    generatedBy?: 'llm' | 'rules' | string
  }
  suggestions?: IncidentAssistSuggestion[]
  hypotheses?: IncidentAssistHypothesis[]
  citations: AgentCitation[]
  relatedEvents: IncidentAssistEvent[]
  relatedNodes: IncidentAssistNode[]
  relatedScenarios: IncidentAssistScenario[]
  disclosure: string
}
