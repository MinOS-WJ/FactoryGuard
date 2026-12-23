<script setup lang="ts">
import { computed, onBeforeUnmount, onMounted, reactive, ref } from 'vue'
import { ElMessage, ElMessageBox } from 'element-plus'
import {
  Aim, Connection, CopyDocument, Cpu, DataLine, Delete, Download, EditPen, Grid,
  Link, Plus, Refresh, Share, Upload, VideoCamera, Warning,
} from '@element-plus/icons-vue'
import HlsPlayer from '../components/HlsPlayer.vue'
import TopologyCircleGraph from '../components/TopologyCircleGraph.vue'
import {
  computeTopologyLayout,
  nodeRect,
  TOPOLOGY_GROUP_PADDING,
  TOPOLOGY_GROUP_CONTENT_TOP_GAP,
  TOPOLOGY_GROUP_HEADER_HEIGHT,
  TOPOLOGY_CANVAS_MIN_WIDTH,
  TOPOLOGY_NODE_HEIGHT,
  TOPOLOGY_NODE_WIDTH,
} from '../utils/topologyLayout'
import { orthogonalRoute } from '../utils/topologyRouting'
import { api, errorMessage } from '../api/client'
import { formatDateTime } from '../utils/format'
import type {
  ConnectorCredential, ConnectorInstance, ConnectorType, ScenarioLink,
  TopologyEdge, TopologyGraph, TopologyNode, TopologyPreview, TopologyScenario,
} from '../api/types'
import { useAuthStore } from '../stores/auth'

interface Site { id: string; name: string; status: string }
interface ConnectorDetail { connector: ConnectorInstance; credentials: ConnectorCredential[] }
interface OneTimeSecret { connectorInstanceId: string; credentialId: string; secret: string; credentialType: string }

const auth = useAuthStore()
const sites = ref<Site[]>([])
const siteId = ref(auth.siteIds[0] || '')
const graph = ref<TopologyGraph | null>(null)
const loading = ref(true)
const saving = ref(false)
const activeSheetId = ref('overview')
const viewMode = ref<'circles' | 'graph'>('circles')
const selectedNodeId = ref('')
const selectedEdgeId = ref('')
const selectedScenarioId = ref('')
const preview = ref<TopologyPreview | null>(null)
const previewLoading = ref(false)
const playlistUrl = ref('')
const startingVideo = ref(false)
const nodeDrawerOpen = ref(false)
const nodeDrawerMode = ref<'view' | 'edit'>('view')
const nodeDrawerForm = reactive({ displayName: '', protocol: '', previewMode: 'NONE', remark: '' })
const manualPositions = reactive<Record<string, { x: number; y: number }>>({})
const importInput = ref<HTMLInputElement>()
let refreshTimer: number | undefined
let dragging: { nodeId: string; startX: number; startY: number; originX: number; originY: number; moved: boolean } | null = null

const nodeKindLabels: Record<string, string> = {
  CAMERA: '摄像头', SENSOR: '传感器', PLC: 'PLC', GATEWAY: '网关',
  EQUIPMENT: '设备', CONNECTOR: '连接器', VIRTUAL: '虚拟节点',
}
const refTypeLabels: Record<string, string> = { DEVICE: '设备', SOURCE: '数据源', CONNECTOR: '连接器', VIRTUAL: '虚拟' }
const previewModeLabels: Record<string, string> = { VIDEO: '视频', TELEMETRY: '遥测', BOTH: '视频+遥测', NONE: '无预览' }
const relationLabels: Record<string, string> = {
  PHYSICAL: '物理连接', PROCESS: '工艺关联', CONTROL: '控制关联', CO_LOCATED: '共址',
  DEPENDENCY: '依赖关系', EVIDENCE: '证据关联', CUSTOM: '自定义关联',
}
const directionLabels: Record<string, string> = { DIRECTED: '有向', UNDIRECTED: '无向' }
const relationColors: Record<string, string> = {
  PHYSICAL: '#2f7d6d', PROCESS: '#c98a2b', CONTROL: '#4d7c9a',
  CO_LOCATED: '#7a6aa8', DEPENDENCY: '#b5563f', EVIDENCE: '#6b7f3a', CUSTOM: '#6d756a',
}
const statusLabels: Record<string, string> = {
  ONLINE: '在线', OFFLINE: '离线', DEGRADED: '异常', UNKNOWN: '未知',
  DISABLED: '已停用', PENDING: '待连接', FAILED: '失败',
}

const canManage = computed(() => auth.can('topology.manage'))
const canConnectorView = computed(() => auth.can('connector.view') || auth.can('device.view') || auth.can('topology.view'))
const canConnectorManage = computed(() => auth.can('connector.manage'))
const nodes = computed(() => graph.value?.nodes || [])
const edges = computed(() => graph.value?.edges || [])
const scenarios = computed(() => graph.value?.scenarios || [])
const scenarioLinks = computed(() => graph.value?.scenarioLinks || [])
const selectedNode = computed(() => nodes.value.find((item) => item.id === selectedNodeId.value) || null)
const selectedEdge = computed(() => edges.value.find((item) => item.id === selectedEdgeId.value) || null)
const selectedScenario = computed(() => scenarios.value.find((item) => item.id === selectedScenarioId.value) || null)
const activePreview = computed(() => preview.value && preview.value.node.id === selectedNodeId.value ? preview.value : null)
const nodeDrawerEdges = computed(() => selectedNode.value
  ? edges.value.filter((edge) => edge.sourceNodeId === selectedNode.value?.id || edge.targetNodeId === selectedNode.value?.id)
  : [])
const nodeDrawerScenarios = computed(() => selectedNode.value
  ? scenarios.value.filter((scenario) => scenario.nodeIds.includes(selectedNode.value?.id || ''))
  : [])
const scenarioNodeIds = computed(() => new Set(scenarios.value.flatMap((scenario) => scenario.nodeIds)))
const unassignedNodes = computed(() => nodes.value.filter((node) => !scenarioNodeIds.value.has(node.id)))
const activeScenario = computed(() => {
  if (!activeSheetId.value.startsWith('scenario:')) return null
  const scenarioId = activeSheetId.value.slice('scenario:'.length)
  return scenarios.value.find((scenario) => scenario.id === scenarioId) || null
})
const activeSheetTitle = computed(() => {
  if (activeScenario.value) return activeScenario.value.name
  if (activeSheetId.value === 'unassigned') return '未归类资产'
  return '全局总览'
})
const activeSheetDescription = computed(() => {
  if (activeScenario.value) {
    return activeScenario.value.remark || '该场景闭包尚未填写运维说明，可在闭包编辑中补充设备关联与工艺用途。'
  }
  if (activeSheetId.value === 'unassigned') return '尚未归入任何场景闭包的设备，按连通关系和设备类型拆分为独立资产组。'
  return '所有场景闭包与未归类资产的全局视图，用于查看跨闭包关系和完整设备网络。'
})
const activeSheetColor = computed(() => {
  if (activeScenario.value) return activeScenario.value.color || '#2f7d6d'
  if (activeSheetId.value === 'unassigned') return '#77847a'
  return '#2f7d6d'
})
const sheetNodeIds = computed(() => {
  if (activeScenario.value) return new Set(activeScenario.value.nodeIds)
  if (activeSheetId.value === 'unassigned') return new Set(unassignedNodes.value.map((node) => node.id))
  return new Set(nodes.value.map((node) => node.id))
})
const sheetNodes = computed(() => nodes.value.filter((node) => sheetNodeIds.value.has(node.id)))
const sheetEdges = computed(() => {
  if (activeSheetId.value === 'overview') return edges.value
  return edges.value.filter((edge) => sheetNodeIds.value.has(edge.sourceNodeId) && sheetNodeIds.value.has(edge.targetNodeId))
})
const boundaryEdges = computed(() => {
  if (activeSheetId.value === 'overview') return []
  return edges.value.filter((edge) => {
    const sourceInside = sheetNodeIds.value.has(edge.sourceNodeId)
    const targetInside = sheetNodeIds.value.has(edge.targetNodeId)
    return sourceInside !== targetInside
  })
})
const layoutScenarios = computed(() => {
  if (activeScenario.value) return [activeScenario.value]
  if (activeSheetId.value === 'unassigned') return []
  return scenarios.value
})

const scenarioHighlight = computed(() => {
  const result = new Set<string>()
  const scenario = selectedScenario.value
  if (!scenario || activeSheetId.value !== 'overview') return result
  for (const nodeId of scenario.nodeIds) result.add(nodeId)
  for (const linkedId of scenario.linkedScenarioIds || []) {
    const linked = scenarios.value.find((item) => item.id === linkedId)
    if (!linked) continue
    for (const nodeId of linked.nodeIds) result.add(nodeId)
  }
  return result
})

const autoLayout = computed(() => computeTopologyLayout(
  sheetNodes.value.map((node) => ({
    id: node.id,
    areaId: node.areaId,
    nodeKind: node.nodeKind,
    layoutX: node.layoutX,
    layoutY: node.layoutY,
  })),
  sheetEdges.value.map((edge) => ({ id: edge.id, sourceNodeId: edge.sourceNodeId, targetNodeId: edge.targetNodeId })),
  layoutScenarios.value.map((scenario) => ({
    id: scenario.id,
    name: scenario.name,
    color: scenario.color,
    nodeIds: scenario.nodeIds,
    linkedScenarioIds: scenario.linkedScenarioIds,
  })),
))

const nodeLayout = computed(() => sheetNodes.value.map((node) => {
  const pos = manualPositions[node.id] || autoLayout.value.positions[node.id] || { x: 24, y: 58 }
  return { node, x: pos.x, y: pos.y }
}))

const layoutGroups = computed(() => autoLayout.value.groups.map((group) => {
  const members = group.nodeIds
    .map((id) => nodeLayout.value.find((item) => item.node.id === id))
    .filter((item): item is NonNullable<typeof item> => Boolean(item))
  if (!members.length) return group
  const left = Math.min(...members.map((item) => item.x)) - TOPOLOGY_GROUP_PADDING
  const right = Math.max(...members.map((item) => item.x + TOPOLOGY_NODE_WIDTH)) + TOPOLOGY_GROUP_PADDING
  const top = Math.min(...members.map((item) => item.y))
    - TOPOLOGY_GROUP_HEADER_HEIGHT - TOPOLOGY_GROUP_CONTENT_TOP_GAP
  const bottom = Math.max(...members.map((item) => item.y + TOPOLOGY_NODE_HEIGHT)) + TOPOLOGY_GROUP_PADDING
  return {
    ...group,
    x: left,
    y: top,
    width: right - left,
    height: bottom - top,
    contentX: left + TOPOLOGY_GROUP_PADDING,
    contentY: top + TOPOLOGY_GROUP_HEADER_HEIGHT + TOPOLOGY_GROUP_CONTENT_TOP_GAP,
  }
}))

const nodeGroup = computed(() => {
  const map = new Map<string, (typeof layoutGroups.value)[number]>()
  for (const group of layoutGroups.value) {
    for (const id of group.nodeIds) map.set(id, group)
  }
  return map
})

const canvasSize = computed(() => {
  let width = Math.max(TOPOLOGY_CANVAS_MIN_WIDTH, autoLayout.value.width)
  let height = activeSheetId.value === 'overview' ? Math.max(540, autoLayout.value.height) : 200
  for (const item of nodeLayout.value) {
    width = Math.max(width, item.x + TOPOLOGY_NODE_WIDTH + 30)
    height = Math.max(height, item.y + TOPOLOGY_NODE_HEIGHT + 30)
  }
  for (const group of layoutGroups.value) {
    width = Math.max(width, group.x + group.width + 24)
    height = Math.max(height, group.y + group.height + 24)
  }
  return { width, height }
})

const edgeLines = computed(() => sheetEdges.value.map((edge) => {
  const source = nodeLayout.value.find((item) => item.node.id === edge.sourceNodeId)
  const target = nodeLayout.value.find((item) => item.node.id === edge.targetNodeId)
  if (!source || !target) return null
  const obstacles = [
    ...nodeLayout.value
      .filter((item) => item.node.id !== edge.sourceNodeId && item.node.id !== edge.targetNodeId)
      .map((item) => nodeRect({ x: item.x, y: item.y })),
    ...layoutGroups.value.map((group) => ({
      x: group.x,
      y: group.y,
      width: group.width,
      height: group.headerHeight,
    })),
  ]
  const route = orthogonalRoute(
    nodeRect({ x: source.x, y: source.y }),
    nodeRect({ x: target.x, y: target.y }),
    obstacles,
    canvasSize.value,
  )
  const sourceGroup = nodeGroup.value.get(edge.sourceNodeId)
  const targetGroup = nodeGroup.value.get(edge.targetNodeId)
  return {
    edge,
    path: route.path,
    bends: route.bends,
    mx: route.labelX,
    my: route.labelY,
    color: relationColors[edge.relationType] || relationColors.CUSTOM,
    dashed: edge.relationType === 'DEPENDENCY' || edge.relationType === 'EVIDENCE',
    crossGroup: Boolean(sourceGroup && targetGroup && sourceGroup.id !== targetGroup.id),
  }
}).filter((item): item is NonNullable<typeof item> => Boolean(item)))

function nodeAccent(nodeId: string) {
  const group = nodeGroup.value.get(nodeId)
  if (group) return group.color
  const edge = edges.value.find((item) => item.sourceNodeId === nodeId || item.targetNodeId === nodeId)
  return edge ? (relationColors[edge.relationType] || relationColors.CUSTOM) : '#9aa49a'
}

async function autoArrange() {
  if (!canManage.value || !sheetNodes.value.length) return
  for (const id of Object.keys(manualPositions)) delete manualPositions[id]
  await saveLayout()
  ElMessage.success('已重新整理闭包分组并生成避障正交走线')
}

function nodeName(id: string) {
  return nodes.value.find((item) => item.id === id)?.displayName || id
}

function nodeById(id: string) {
  return nodes.value.find((item) => item.id === id)
}

function groupNodes(group: { nodeIds: string[] }) {
  return group.nodeIds.map((id) => nodeById(id)).filter((node): node is TopologyNode => Boolean(node))
}

function nodeRelationCount(nodeId: string) {
  return edges.value.filter((edge) => edge.sourceNodeId === nodeId || edge.targetNodeId === nodeId).length
}

function nodeRelationSummary(nodeId: string) {
  const types = [...new Set(edges.value
    .filter((edge) => edge.sourceNodeId === nodeId || edge.targetNodeId === nodeId)
    .map((edge) => relationLabels[edge.relationType] || edge.relationType))]
  return types.slice(0, 2).join(' · ') || '暂无关联'
}

function groupRelationCount(group: { nodeIds: string[] }) {
  const ids = new Set(group.nodeIds)
  return edges.value.filter((edge) => ids.has(edge.sourceNodeId) && ids.has(edge.targetNodeId)).length
}

function groupDescription(group: { scenarioId?: string; kind: 'SCENARIO' | 'UNASSIGNED' }) {
  if (group.kind === 'UNASSIGNED') return '尚未归入场景闭包，点击节点查看属性与关联。'
  return scenarios.value.find((scenario) => scenario.id === group.scenarioId)?.remark || '场景闭包内设备卡片，按统一网格自动排列。'
}

function openNodeDrawer(node: TopologyNode) {
  selectedEdgeId.value = ''
  selectedNodeId.value = node.id
  playlistUrl.value = ''
  nodeDrawerMode.value = 'view'
  Object.assign(nodeDrawerForm, {
    displayName: node.displayName,
    protocol: node.protocol,
    previewMode: node.previewMode,
    remark: node.remark,
  })
  nodeDrawerOpen.value = true
  void loadPreview(node.id)
}

function openNodeDrawerById(nodeId: string) {
  const node = nodeById(nodeId)
  if (node) openNodeDrawer(node)
}

function beginNodeDrawerEdit() {
  const node = selectedNode.value
  if (!node || !canManage.value) return
  Object.assign(nodeDrawerForm, {
    displayName: node.displayName,
    protocol: node.protocol,
    previewMode: node.previewMode,
    remark: node.remark,
  })
  nodeDrawerMode.value = 'edit'
}

function cancelNodeDrawerEdit() {
  const node = selectedNode.value
  if (!node) return
  Object.assign(nodeDrawerForm, {
    displayName: node.displayName,
    protocol: node.protocol,
    previewMode: node.previewMode,
    remark: node.remark,
  })
  nodeDrawerMode.value = 'view'
}

async function saveNodeDrawer() {
  const node = selectedNode.value
  if (!node || !canManage.value) return
  if (!nodeDrawerForm.displayName.trim()) {
    ElMessage.warning('请填写节点名称')
    return
  }
  saving.value = true
  try {
    await api(`/api/topology/nodes/${encodeURIComponent(node.id)}`, {
      method: 'put',
      data: {
        displayName: nodeDrawerForm.displayName.trim(),
        protocol: nodeDrawerForm.protocol.trim(),
        previewMode: nodeDrawerForm.previewMode,
        remark: nodeDrawerForm.remark,
      },
    })
    ElMessage.success('节点信息已保存')
    nodeDrawerMode.value = 'view'
    await loadGraph(true)
  } catch (error) {
    ElMessage.error(errorMessage(error))
  } finally {
    saving.value = false
  }
}

function edgePeer(edge: TopologyEdge) {
  if (!selectedNode.value) return null
  const peerId = edge.sourceNodeId === selectedNode.value.id ? edge.targetNodeId : edge.sourceNodeId
  return nodeById(peerId)
}

function statusLabel(value: string) {
  return statusLabels[value] || value || '未知'
}

function statusTagType(value: string) {
  if (value === 'ONLINE') return 'success'
  if (value === 'DEGRADED' || value === 'UNKNOWN' || value === 'PENDING') return 'warning'
  if (value === 'OFFLINE' || value === 'FAILED' || value === 'DISABLED') return 'danger'
  return 'info'
}

function scenarioName(id: string) {
  return scenarios.value.find((item) => item.id === id)?.name || id
}

function nodeScenarioLabel(nodeId: string) {
  const owner = scenarios.value.find((scenario) => scenario.nodeIds.includes(nodeId))
  return owner?.name || '未归类资产'
}

function telemetryValue(point: { latest?: { value: unknown; observedAt: string; quality: string }; unit: string }) {
  if (!point.latest) return '—'
  const value = point.latest.value
  if (value === null || value === undefined) return '—'
  const text = typeof value === 'boolean' ? (value ? 'true' : 'false') : String(value)
  return point.unit ? `${text} ${point.unit}` : text
}

async function loadSites() {
  try {
    const data = await api<{ sites: Site[] }>('/api/sites')
    sites.value = data.sites || []
    if (!siteId.value) siteId.value = sites.value[0]?.id || ''
  } catch {
    sites.value = []
  }
}

async function loadGraph(quiet = false) {
  if (!quiet) loading.value = true
  try {
    const query = siteId.value ? `?siteId=${encodeURIComponent(siteId.value)}` : ''
    const data = await api<TopologyGraph>(`/api/topology/graph${query}`)
    graph.value = data
    if (activeSheetId.value.startsWith('scenario:')) {
      const scenarioId = activeSheetId.value.slice('scenario:'.length)
      if (!data.scenarios.some((scenario) => scenario.id === scenarioId)) {
        activeSheetId.value = 'overview'
        selectedScenarioId.value = ''
      }
    }
    if (activeSheetId.value === 'unassigned') {
      const assigned = new Set(data.scenarios.flatMap((scenario) => scenario.nodeIds))
      if (!data.nodes.some((node) => !assigned.has(node.id))) activeSheetId.value = 'overview'
    }
    const known = new Set(data.nodes.map((node) => node.id))
    for (const id of Object.keys(manualPositions)) {
      if (!known.has(id)) delete manualPositions[id]
    }
    if (selectedNodeId.value && !sheetNodeIds.value.has(selectedNodeId.value)) {
      selectedNodeId.value = ''
      preview.value = null
      nodeDrawerOpen.value = false
    } else if (selectedNodeId.value) {
      void loadPreview(selectedNodeId.value, true)
    }
    if (selectedEdgeId.value && !sheetEdges.value.some((item) => item.id === selectedEdgeId.value)) selectedEdgeId.value = ''
    if (selectedScenarioId.value && !data.scenarios.some((item) => item.id === selectedScenarioId.value)) {
      selectedScenarioId.value = ''
    }
    if (canConnectorView.value) void loadConnectors(true)
  } catch (error) {
    ElMessage.error(errorMessage(error))
  } finally {
    loading.value = false
  }
}

async function loadPreview(nodeId: string, quiet = false) {
  if (!quiet) previewLoading.value = true
  try {
    const data = await api<TopologyPreview>(`/api/topology/nodes/${encodeURIComponent(nodeId)}/preview`)
    if (selectedNodeId.value === nodeId) preview.value = data
  } catch (error) {
    if (selectedNodeId.value === nodeId) preview.value = null
    if (!quiet) ElMessage.error(errorMessage(error))
  } finally {
    previewLoading.value = false
  }
}

function selectNode(nodeId: string) {
  if (!sheetNodeIds.value.has(nodeId)) {
    const owner = scenarios.value.find((scenario) => scenario.nodeIds.includes(nodeId))
    selectSheet(owner ? `scenario:${owner.id}` : 'unassigned')
  }
  selectedEdgeId.value = ''
  selectedNodeId.value = nodeId
  playlistUrl.value = ''
  void loadPreview(nodeId)
}

function selectEdge(edgeId: string) {
  selectedNodeId.value = ''
  selectedScenarioId.value = ''
  selectedEdgeId.value = edgeId
  preview.value = null
  playlistUrl.value = ''
}

function selectSheet(sheetId: string) {
  if (sheetId.startsWith('scenario:')) {
    const scenarioId = sheetId.slice('scenario:'.length)
    if (!scenarios.value.some((scenario) => scenario.id === scenarioId)) return
    activeSheetId.value = sheetId
    selectedScenarioId.value = scenarioId
  } else {
    activeSheetId.value = sheetId
    selectedScenarioId.value = ''
  }
  selectedNodeId.value = ''
  selectedEdgeId.value = ''
  preview.value = null
  playlistUrl.value = ''
  nodeDrawerOpen.value = false
  nodeDrawerMode.value = 'view'
  for (const id of Object.keys(manualPositions)) delete manualPositions[id]
}

function selectScenario(scenarioId: string) {
  selectSheet(`scenario:${scenarioId}`)
}

function focusBoundaryEdge(edge: TopologyEdge) {
  selectSheet('overview')
  selectedEdgeId.value = edge.id
}

function clearSelection() {
  selectedNodeId.value = ''
  selectedEdgeId.value = ''
  selectedScenarioId.value = ''
  preview.value = null
  playlistUrl.value = ''
  nodeDrawerOpen.value = false
  nodeDrawerMode.value = 'view'
}

function onNodePointerDown(event: PointerEvent, node: TopologyNode) {
  if (event.button !== 0) return
  const target = event.target as HTMLElement | null
  if (target?.closest('button')) return
  const current = nodeLayout.value.find((item) => item.node.id === node.id)
  const pos = current ? { x: current.x, y: current.y } : { x: 0, y: 0 }
  dragging = {
    nodeId: node.id, startX: event.clientX, startY: event.clientY,
    originX: pos.x, originY: pos.y, moved: false,
  }
  window.addEventListener('pointermove', onPointerMove)
  window.addEventListener('pointerup', onPointerUp)
}

function onPointerMove(event: PointerEvent) {
  if (!dragging) return
  const dx = event.clientX - dragging.startX
  const dy = event.clientY - dragging.startY
  if (Math.abs(dx) + Math.abs(dy) > 4) dragging.moved = true
  manualPositions[dragging.nodeId] = {
    x: Math.max(8, dragging.originX + dx),
    y: Math.max(8, dragging.originY + dy),
  }
}

function onPointerUp() {
  window.removeEventListener('pointermove', onPointerMove)
  window.removeEventListener('pointerup', onPointerUp)
  const current = dragging
  dragging = null
  if (!current) return
  if (current.moved) void saveLayout()
  else openNodeDrawerById(current.nodeId)
}

async function saveLayout() {
  if (!canManage.value) return
  const payload = nodeLayout.value.map((item) => ({
    nodeId: item.node.id,
    layoutX: item.x,
    layoutY: item.y,
  }))
  if (!payload.length) return
  try {
    await api('/api/topology/layout', { method: 'post', data: { nodes: payload } })
  } catch (error) {
    ElMessage.warning(`布局保存失败：${errorMessage(error)}`)
  }
}

async function startVideo() {
  const channelId = activePreview.value?.video?.channelId
  if (!channelId || startingVideo.value) return
  startingVideo.value = true
  playlistUrl.value = ''
  try {
    const data = await api<{ playlistUrl: string }>(`/api/channels/${encodeURIComponent(channelId)}/hls-session`, { method: 'post' })
    playlistUrl.value = data.playlistUrl
  } catch (error) {
    ElMessage.error(`视频预览建立失败：${errorMessage(error)}`)
  } finally {
    startingVideo.value = false
  }
}

/* ---------------- 节点编辑 ---------------- */
const nodeDialog = ref(false)
const nodeMode = ref<'create' | 'edit'>('create')
const nodeForm = reactive({
  nodeId: '', siteId: '', areaId: '', nodeKind: 'SENSOR', refType: 'VIRTUAL',
  refId: '', displayName: '', protocol: '', previewMode: 'NONE', remark: '',
})

function openCreateNode() {
  Object.assign(nodeForm, {
    nodeId: '', siteId: siteId.value, areaId: activeScenario.value?.areaId || '', nodeKind: 'SENSOR', refType: 'VIRTUAL',
    refId: '', displayName: '', protocol: '', previewMode: 'NONE', remark: '',
  })
  nodeMode.value = 'create'
  nodeDialog.value = true
}

function openEditNode() {
  const node = selectedNode.value
  if (!node) return
  Object.assign(nodeForm, {
    nodeId: node.id, siteId: node.siteId, areaId: node.areaId, nodeKind: node.nodeKind,
    refType: node.refType, refId: node.refId, displayName: node.displayName,
    protocol: node.protocol, previewMode: node.previewMode, remark: node.remark,
  })
  nodeMode.value = 'edit'
  nodeDialog.value = true
}

async function saveNode() {
  if (!nodeForm.siteId || !nodeForm.displayName.trim()) {
    ElMessage.warning('请填写场所与节点名称')
    return
  }
  if (nodeMode.value === 'create' && nodeForm.refType !== 'VIRTUAL' && !nodeForm.refId.trim()) {
    ElMessage.warning('引用设备/数据源/连接器时必须填写引用 ID')
    return
  }
  saving.value = true
  try {
    if (nodeMode.value === 'create') {
      const targetScenario = activeScenario.value
      const created = await api<{ nodeId: string }>('/api/topology/nodes', {
        method: 'post',
        data: {
          siteId: nodeForm.siteId, areaId: nodeForm.areaId, nodeKind: nodeForm.nodeKind,
          refType: nodeForm.refType, refId: nodeForm.refType === 'VIRTUAL' ? '' : nodeForm.refId.trim(),
          displayName: nodeForm.displayName.trim(), protocol: nodeForm.protocol.trim(),
          previewMode: nodeForm.previewMode, remark: nodeForm.remark,
        },
      })
      if (targetScenario && created.nodeId) {
        try {
          await api(`/api/scenarios/${encodeURIComponent(targetScenario.id)}`, {
            method: 'put',
            data: {
              siteId: targetScenario.siteId,
              areaId: targetScenario.areaId,
              name: targetScenario.name,
              color: targetScenario.color,
              remark: targetScenario.remark,
              nodeIds: [...new Set([...targetScenario.nodeIds, created.nodeId])],
            },
          })
        } catch (error) {
          ElMessage.warning(`节点已创建，但加入当前闭包失败：${errorMessage(error)}`)
        }
      }
      ElMessage.success('拓扑节点已创建')
    } else {
      await api(`/api/topology/nodes/${encodeURIComponent(nodeForm.nodeId)}`, {
        method: 'put',
        data: {
          displayName: nodeForm.displayName.trim(), protocol: nodeForm.protocol.trim(),
          previewMode: nodeForm.previewMode, remark: nodeForm.remark,
        },
      })
      ElMessage.success('拓扑节点已更新')
    }
    nodeDialog.value = false
    await loadGraph(true)
  } catch (error) {
    ElMessage.error(errorMessage(error))
  } finally {
    saving.value = false
  }
}

/* ---------------- 关联边 ---------------- */
const edgeDialog = ref(false)
const edgeForm = reactive({
  siteId: '', sourceNodeId: '', targetNodeId: '', relationType: 'PHYSICAL',
  direction: 'UNDIRECTED', remark: '',
})

function openCreateEdge(sourceNodeId = '') {
  Object.assign(edgeForm, {
    siteId: siteId.value, sourceNodeId, targetNodeId: '', relationType: 'PHYSICAL',
    direction: 'UNDIRECTED', remark: '',
  })
  edgeDialog.value = true
}

async function saveEdge() {
  if (!edgeForm.sourceNodeId || !edgeForm.targetNodeId) {
    ElMessage.warning('请选择关联的两个节点')
    return
  }
  if (edgeForm.sourceNodeId === edgeForm.targetNodeId) {
    ElMessage.warning('不能把节点关联到自身')
    return
  }
  saving.value = true
  try {
    await api('/api/topology/edges', {
      method: 'post',
      data: {
        siteId: edgeForm.siteId, sourceNodeId: edgeForm.sourceNodeId,
        targetNodeId: edgeForm.targetNodeId, relationType: edgeForm.relationType,
        direction: edgeForm.direction, remark: edgeForm.remark,
      },
    })
    ElMessage.success('节点关联已建立')
    edgeDialog.value = false
    await loadGraph(true)
  } catch (error) {
    ElMessage.error(errorMessage(error))
  } finally {
    saving.value = false
  }
}

async function deleteEdge(edgeId: string) {
  try {
    await ElMessageBox.confirm('确认删除这条节点关联？场景闭包内的关联会同步变化。', '删除关联', {
      type: 'warning', confirmButtonText: '删除', cancelButtonText: '取消',
    })
  } catch {
    return
  }
  try {
    await api(`/api/topology/edges/${encodeURIComponent(edgeId)}`, { method: 'delete' })
    selectedEdgeId.value = ''
    ElMessage.success('关联已删除')
    await loadGraph(true)
  } catch (error) {
    ElMessage.error(errorMessage(error))
  }
}

/* ---------------- 场景闭包 ---------------- */
const scenarioDialog = ref(false)
const scenarioMode = ref<'create' | 'edit'>('create')
const scenarioForm = reactive({
  scenarioId: '', siteId: '', areaId: '', name: '', color: '#2f7d6d', remark: '', nodeIds: [] as string[],
})

function openCreateScenario() {
  Object.assign(scenarioForm, {
    scenarioId: '', siteId: siteId.value, areaId: '', name: '', color: '#2f7d6d', remark: '', nodeIds: [],
  })
  scenarioMode.value = 'create'
  scenarioDialog.value = true
}

function openEditScenario(item: TopologyScenario) {
  Object.assign(scenarioForm, {
    scenarioId: item.id, siteId: item.siteId, areaId: item.areaId, name: item.name,
    color: item.color, remark: item.remark, nodeIds: [...item.nodeIds],
  })
  scenarioMode.value = 'edit'
  scenarioDialog.value = true
}

async function saveScenario() {
  if (!scenarioForm.siteId || !scenarioForm.name.trim()) {
    ElMessage.warning('请填写场景名称')
    return
  }
  if (!scenarioForm.nodeIds.length) {
    ElMessage.warning('场景闭包至少需要包含一个节点')
    return
  }
  saving.value = true
  try {
    const payload = {
      siteId: scenarioForm.siteId, areaId: scenarioForm.areaId, name: scenarioForm.name.trim(),
      color: scenarioForm.color, remark: scenarioForm.remark, nodeIds: scenarioForm.nodeIds,
    }
    if (scenarioMode.value === 'create') {
      const created = await api<{ scenarioId: string }>('/api/scenarios', { method: 'post', data: payload })
      ElMessage.success('场景闭包已创建')
      scenarioDialog.value = false
      await loadGraph(true)
      selectSheet(`scenario:${created.scenarioId}`)
      return
    } else {
      await api(`/api/scenarios/${encodeURIComponent(scenarioForm.scenarioId)}`, { method: 'put', data: payload })
      ElMessage.success('场景闭包已更新')
    }
    scenarioDialog.value = false
    await loadGraph(true)
  } catch (error) {
    ElMessage.error(errorMessage(error))
  } finally {
    saving.value = false
  }
}

async function disableScenario(item: TopologyScenario) {
  try {
    await ElMessageBox.confirm(`确认停用场景“${item.name}”？停用后不再参与闭包关联与高亮。`, '停用场景', {
      type: 'warning', confirmButtonText: '停用', cancelButtonText: '取消',
    })
  } catch {
    return
  }
  try {
    await api(`/api/scenarios/${encodeURIComponent(item.id)}/disable`, { method: 'post' })
    if (selectedScenarioId.value === item.id) selectedScenarioId.value = ''
    if (activeSheetId.value === `scenario:${item.id}`) activeSheetId.value = 'overview'
    ElMessage.success('场景已停用')
    await loadGraph(true)
  } catch (error) {
    ElMessage.error(errorMessage(error))
  }
}

/* ---------------- 场景关联 ---------------- */
const scenarioLinkDialog = ref(false)
const scenarioLinkForm = reactive({
  siteId: '', sourceScenarioId: '', targetScenarioId: '', relationType: 'CUSTOM',
  direction: 'UNDIRECTED', remark: '',
})

function openCreateScenarioLink() {
  Object.assign(scenarioLinkForm, {
    siteId: siteId.value, sourceScenarioId: selectedScenarioId.value || '', targetScenarioId: '',
    relationType: 'CUSTOM', direction: 'UNDIRECTED', remark: '',
  })
  scenarioLinkDialog.value = true
}

async function saveScenarioLink() {
  if (!scenarioLinkForm.sourceScenarioId || !scenarioLinkForm.targetScenarioId) {
    ElMessage.warning('请选择需要关联的两个场景')
    return
  }
  if (scenarioLinkForm.sourceScenarioId === scenarioLinkForm.targetScenarioId) {
    ElMessage.warning('场景不能关联到自身')
    return
  }
  saving.value = true
  try {
    await api('/api/scenario-links', { method: 'post', data: { ...scenarioLinkForm } })
    ElMessage.success('场景关联已建立')
    scenarioLinkDialog.value = false
    await loadGraph(true)
  } catch (error) {
    ElMessage.error(errorMessage(error))
  } finally {
    saving.value = false
  }
}

async function deleteScenarioLink(link: ScenarioLink) {
  try {
    await ElMessageBox.confirm(`确认删除场景“${scenarioName(link.sourceScenarioId)}”与“${scenarioName(link.targetScenarioId)}”之间的关联？`, '删除场景关联', {
      type: 'warning', confirmButtonText: '删除', cancelButtonText: '取消',
    })
  } catch {
    return
  }
  try {
    await api(`/api/scenario-links/${encodeURIComponent(link.id)}`, { method: 'delete' })
    ElMessage.success('场景关联已删除')
    await loadGraph(true)
  } catch (error) {
    ElMessage.error(errorMessage(error))
  }
}

/* ---------------- 连接器网关 ---------------- */
const connectorDialog = ref(false)
const connectors = ref<ConnectorInstance[]>([])
const connectorTypes = ref<ConnectorType[]>([])
const connectorLoading = ref(false)
const selectedConnectorId = ref('')
const connectorDetail = ref<ConnectorDetail | null>(null)
const connectorFormVisible = ref(false)
const connectorEditId = ref('')
const connectorForm = reactive({
  connectorId: '', displayName: '', siteId: '', areaId: '', sourceId: '', deviceId: '',
  configText: '{}', pointMappingText: '',
})
const healthForm = reactive({ status: 'PENDING', lastErrorCode: '' })
const probeResult = ref<Record<string, unknown> | null>(null)
const probing = ref(false)
const oneTimeSecret = ref<OneTimeSecret | null>(null)
const credentialType = ref('PROTOCOL')
const credentialSecret = ref('')

async function loadConnectorTypes() {
  try {
    const data = await api<{ connectorTypes: ConnectorType[] }>('/api/connector-types')
    connectorTypes.value = data.connectorTypes || []
  } catch (error) {
    ElMessage.error(errorMessage(error))
  }
}

async function loadConnectors(quiet = false) {
  if (!quiet) connectorLoading.value = true
  try {
    const query = siteId.value ? `?siteId=${encodeURIComponent(siteId.value)}` : ''
    const data = await api<{ connectors: ConnectorInstance[] }>(`/api/connectors${query}`)
    connectors.value = data.connectors || []
    if (selectedConnectorId.value && !connectors.value.some((item) => item.id === selectedConnectorId.value)) {
      selectedConnectorId.value = ''
      connectorDetail.value = null
    }
    if (selectedConnectorId.value) await loadConnectorDetail(selectedConnectorId.value)
  } catch (error) {
    if (!quiet) ElMessage.error(errorMessage(error))
  } finally {
    connectorLoading.value = false
  }
}

async function loadConnectorDetail(id: string) {
  try {
    const data = await api<ConnectorDetail>(`/api/connectors/${encodeURIComponent(id)}`)
    connectorDetail.value = data
    healthForm.status = data.connector.status
    healthForm.lastErrorCode = data.connector.lastErrorCode || ''
  } catch (error) {
    connectorDetail.value = null
    ElMessage.error(errorMessage(error))
  }
}

async function openConnectorDialog() {
  connectorDialog.value = true
  connectorFormVisible.value = false
  probeResult.value = null
  oneTimeSecret.value = null
  await Promise.all([loadConnectorTypes(), loadConnectors()])
}

async function selectConnector(id: string) {
  selectedConnectorId.value = id
  probeResult.value = null
  await loadConnectorDetail(id)
}

function openCreateConnectorForm() {
  connectorEditId.value = ''
  Object.assign(connectorForm, {
    connectorId: connectorTypes.value[0]?.connectorId || '', displayName: '', siteId: siteId.value,
    areaId: '', sourceId: '', deviceId: '', configText: '{}', pointMappingText: '',
  })
  connectorFormVisible.value = true
  probeResult.value = null
}

function openEditConnectorForm(item: ConnectorInstance) {
  connectorEditId.value = item.id
  Object.assign(connectorForm, {
    connectorId: item.connectorId, displayName: item.displayName, siteId: item.siteId,
    areaId: item.areaId, sourceId: item.sourceId, deviceId: item.deviceId,
    configText: JSON.stringify(item.config || {}, null, 2),
    pointMappingText: item.pointMapping ? JSON.stringify(item.pointMapping, null, 2) : '',
  })
  connectorFormVisible.value = true
  probeResult.value = null
}

function parseJsonText(text: string, label: string): unknown {
  const trimmed = text.trim()
  if (!trimmed) return undefined
  try {
    return JSON.parse(trimmed)
  } catch {
    throw new Error(`${label} 不是合法 JSON`)
  }
}

async function saveConnector() {
  if (!connectorForm.siteId || !connectorForm.displayName.trim() || !connectorForm.connectorId) {
    ElMessage.warning('请填写场所、连接器类型和名称')
    return
  }
  let config: Record<string, unknown>
  let pointMapping: unknown
  try {
    const parsedConfig = parseJsonText(connectorForm.configText, '连接器配置')
    if (parsedConfig === undefined) config = {}
    else if (typeof parsedConfig !== 'object' || parsedConfig === null || Array.isArray(parsedConfig)) {
      ElMessage.warning('连接器配置必须是 JSON 对象')
      return
    } else config = parsedConfig as Record<string, unknown>
    pointMapping = parseJsonText(connectorForm.pointMappingText, '点位映射')
  } catch (error) {
    ElMessage.warning(errorMessage(error))
    return
  }
  saving.value = true
  try {
    const payload: Record<string, unknown> = {
      connectorId: connectorForm.connectorId, siteId: connectorForm.siteId,
      areaId: connectorForm.areaId, sourceId: connectorForm.sourceId, deviceId: connectorForm.deviceId,
      displayName: connectorForm.displayName.trim(), config,
    }
    if (pointMapping !== undefined) payload.pointMapping = pointMapping
    if (connectorEditId.value) {
      await api(`/api/connectors/${encodeURIComponent(connectorEditId.value)}`, { method: 'put', data: payload })
      ElMessage.success('连接器已更新')
    } else {
      await api('/api/connectors', { method: 'post', data: payload })
      ElMessage.success('连接器已创建')
    }
    connectorFormVisible.value = false
    await loadConnectors()
  } catch (error) {
    ElMessage.error(errorMessage(error))
  } finally {
    saving.value = false
  }
}

async function deleteConnector(item: ConnectorInstance) {
  try {
    await ElMessageBox.confirm(`确认删除连接器“${item.displayName}”？`, '删除连接器', {
      type: 'warning', confirmButtonText: '删除', cancelButtonText: '取消',
    })
  } catch {
    return
  }
  try {
    await api(`/api/connectors/${encodeURIComponent(item.id)}`, { method: 'delete' })
    if (selectedConnectorId.value === item.id) {
      selectedConnectorId.value = ''
      connectorDetail.value = null
    }
    ElMessage.success('连接器已删除')
    await loadConnectors()
  } catch (error) {
    ElMessage.error(errorMessage(error))
  }
}

async function saveConnectorHealth() {
  const id = selectedConnectorId.value
  if (!id) return
  saving.value = true
  try {
    await api(`/api/connectors/${encodeURIComponent(id)}/health`, {
      method: 'post',
      data: { status: healthForm.status, lastErrorCode: healthForm.lastErrorCode.trim() },
    })
    ElMessage.success('连接器健康状态已更新')
    await loadConnectors(true)
  } catch (error) {
    ElMessage.error(errorMessage(error))
  } finally {
    saving.value = false
  }
}

async function probeConnector(connectorId?: string) {
  if (probing.value) return
  const id = connectorId || connectorForm.connectorId
  if (!id) {
    ElMessage.warning('请选择连接器类型')
    return
  }
  probing.value = true
  probeResult.value = null
  try {
    const payload: Record<string, unknown> = { connectorId: id }
    if (!connectorEditId.value && connectorFormVisible.value && connectorForm.configText.trim()) {
      try {
        const parsed = parseJsonText(connectorForm.configText, '连接器配置')
        if (parsed && typeof parsed === 'object' && !Array.isArray(parsed)) payload.config = parsed
      } catch {
        // 配置尚未填写完整时只做声明探测
      }
    }
    probeResult.value = await api<Record<string, unknown>>('/api/connectors/probe', { method: 'post', data: payload })
  } catch (error) {
    ElMessage.error(`探测失败：${errorMessage(error)}`)
  } finally {
    probing.value = false
  }
}

async function createCredential() {
  const id = selectedConnectorId.value
  if (!id) return
  saving.value = true
  oneTimeSecret.value = null
  try {
    const payload: Record<string, unknown> = { credentialType: credentialType.value || 'PROTOCOL' }
    if (credentialSecret.value.trim()) payload.secret = credentialSecret.value.trim()
    const data = await api<OneTimeSecret>(`/api/connectors/${encodeURIComponent(id)}/credentials`, { method: 'post', data: payload })
    oneTimeSecret.value = data
    credentialSecret.value = ''
    ElMessage.success('凭据已创建，请立即保存一次性密钥')
    await loadConnectors(true)
  } catch (error) {
    ElMessage.error(errorMessage(error))
  } finally {
    saving.value = false
  }
}

async function rotateCredential() {
  const id = selectedConnectorId.value
  if (!id) return
  saving.value = true
  oneTimeSecret.value = null
  try {
    const data = await api<OneTimeSecret>(`/api/connectors/${encodeURIComponent(id)}/rotate-credential`, {
      method: 'post', data: { credentialType: credentialType.value || 'PROTOCOL' },
    })
    oneTimeSecret.value = data
    ElMessage.success('凭据已轮换，请立即保存一次性密钥')
    await loadConnectors(true)
  } catch (error) {
    ElMessage.error(errorMessage(error))
  } finally {
    saving.value = false
  }
}

async function disableCredential(credentialId: string) {
  const id = selectedConnectorId.value
  if (!id) return
  try {
    await ElMessageBox.confirm('确认停用该凭据？停用后连接器无法再使用它完成认证。', '停用凭据', {
      type: 'warning', confirmButtonText: '停用', cancelButtonText: '取消',
    })
  } catch {
    return
  }
  try {
    await api(`/api/connectors/${encodeURIComponent(id)}/credentials/${encodeURIComponent(credentialId)}/disable`, { method: 'post' })
    ElMessage.success('凭据已停用')
    await loadConnectors(true)
  } catch (error) {
    ElMessage.error(errorMessage(error))
  }
}

async function copySecret() {
  const secret = oneTimeSecret.value?.secret
  if (!secret) return
  try {
    await navigator.clipboard.writeText(secret)
    ElMessage.success('一次性密钥已复制')
  } catch {
    ElMessage.warning('浏览器未允许剪贴板访问，请手动复制')
  }
}

function clearOneTimeSecret() {
  oneTimeSecret.value = null
}

/* ---------------- 设备网络配置导入导出 ---------------- */
async function exportNetwork() {
  try {
    const query = siteId.value ? `?siteId=${encodeURIComponent(siteId.value)}` : ''
    const data = await api<Record<string, unknown>>(`/api/device-network/export${query}`)
    const blob = new Blob([JSON.stringify(data, null, 2)], { type: 'application/json' })
    const url = URL.createObjectURL(blob)
    const anchor = document.createElement('a')
    anchor.href = url
    anchor.download = 'factoryguard-device-network.json'
    anchor.click()
    URL.revokeObjectURL(url)
    ElMessage.success('设备网络配置已导出')
  } catch (error) {
    ElMessage.error(`导出失败：${errorMessage(error)}`)
  }
}

function triggerImport() {
  importInput.value?.click()
}

async function onImportFile(event: Event) {
  const input = event.target as HTMLInputElement
  const file = input.files?.[0]
  input.value = ''
  if (!file) return
  try {
    const text = await file.text()
    const config = JSON.parse(text)
    await api('/api/device-network/import', { method: 'post', data: config })
    ElMessage.success('设备网络配置已导入')
    clearSelection()
    await loadGraph()
  } catch (error) {
    ElMessage.error(`导入失败：${errorMessage(error)}`)
  }
}

function onBusinessEvent() {
  void loadGraph(true)
}

onMounted(async () => {
  await loadSites()
  await loadGraph()
  window.addEventListener('fg:event', onBusinessEvent)
  refreshTimer = window.setInterval(() => {
    if (!loading.value && !dragging && !nodeDialog.value && !edgeDialog.value && !scenarioDialog.value) {
      void loadGraph(true)
    }
  }, 30_000)
})

onBeforeUnmount(() => {
  window.removeEventListener('fg:event', onBusinessEvent)
  window.removeEventListener('pointermove', onPointerMove)
  window.removeEventListener('pointerup', onPointerUp)
  if (refreshTimer !== undefined) window.clearInterval(refreshTimer)
})
</script>

<template>
  <div v-loading="loading" class="page-stack topology-page">
    <section class="toolbar-card topology-toolbar">
      <div class="toolbar-heading">
        <b>设备网络拓扑</b>
        <span>{{ nodes.length }} 节点 · {{ edges.length }} 关联 · {{ scenarios.length }} 场景 · {{ connectors.length }} 连接器</span>
      </div>
      <div class="toolbar-actions">
        <el-select v-model="siteId" placeholder="选择场所" style="width: 160px" @change="loadGraph()">
          <el-option v-for="site in sites" :key="site.id" :label="site.name" :value="site.id" />
        </el-select>
        <el-button v-if="canManage" type="primary" :icon="Plus" @click="openCreateNode">新增节点</el-button>
        <el-button v-if="canManage" :icon="Link" :disabled="nodes.length < 2" @click="openCreateEdge()">建立关联</el-button>
        <el-button v-if="canManage" :icon="Grid" @click="openCreateScenario">新建场景</el-button>
        <el-button v-if="canManage" :icon="Share" :disabled="scenarios.length < 2" @click="openCreateScenarioLink">场景关联</el-button>
        <el-button v-if="canConnectorView" :icon="Cpu" @click="openConnectorDialog">连接器</el-button>
        <el-button v-if="canManage" :icon="Download" @click="exportNetwork">导出配置</el-button>
        <el-button v-if="canManage" :icon="Upload" @click="triggerImport">导入配置</el-button>
        <el-button v-if="canManage && viewMode === 'graph'" :icon="Aim" @click="autoArrange">重排闭包</el-button>
        <el-button :icon="Refresh" @click="loadGraph()">刷新</el-button>
        <input ref="importInput" class="topology-import-input" type="file" accept="application/json,.json" @change="onImportFile" />
      </div>
    </section>

    <section class="panel topology-workbook" data-testid="topology-workbook">
      <div class="topology-sheet-tabs" role="tablist" aria-label="设备网络逻辑分表">
        <button
          type="button"
          class="topology-sheet-tab"
          :class="{ active: activeSheetId === 'overview' }"
          role="tab"
          :aria-selected="activeSheetId === 'overview'"
          data-sheet-id="overview"
          @click="selectSheet('overview')"
        >
          <el-icon><Grid /></el-icon>
          <span>全局总览</span>
          <small>{{ nodes.length }}</small>
        </button>
        <button
          v-for="item in scenarios"
          :key="item.id"
          type="button"
          class="topology-sheet-tab topology-sheet-tab--scenario"
          :class="{ active: activeSheetId === `scenario:${item.id}` }"
          :style="{ '--sheet-color': item.color }"
          role="tab"
          :aria-selected="activeSheetId === `scenario:${item.id}`"
          :data-sheet-id="`scenario:${item.id}`"
          @click="selectScenario(item.id)"
        >
          <i />
          <span>{{ item.name }}</span>
          <small>{{ item.nodeIds.length }}</small>
        </button>
        <button
          v-if="unassignedNodes.length"
          type="button"
          class="topology-sheet-tab topology-sheet-tab--unassigned"
          :class="{ active: activeSheetId === 'unassigned' }"
          role="tab"
          :aria-selected="activeSheetId === 'unassigned'"
          data-sheet-id="unassigned"
          @click="selectSheet('unassigned')"
        >
          <el-icon><Connection /></el-icon>
          <span>未归类资产</span>
          <small>{{ unassignedNodes.length }}</small>
        </button>
        <button v-if="canManage" type="button" class="topology-sheet-add" @click="openCreateScenario">
          <el-icon><Plus /></el-icon>
          <span>新建闭包分表</span>
        </button>
      </div>
      <div class="topology-sheet-summary" :style="{ '--sheet-color': activeSheetColor }">
        <div class="topology-sheet-summary-title">
          <i />
          <div>
            <b>{{ activeSheetTitle }}</b>
            <small>{{ activeSheetId === 'overview' ? '工作簿总表' : activeScenario ? '场景闭包分表' : '未归类资产分表' }}</small>
          </div>
        </div>
        <p>{{ activeSheetDescription }}</p>
        <div class="topology-sheet-summary-stats">
          <span><b>{{ sheetNodes.length }}</b> 节点</span>
          <span><b>{{ sheetEdges.length }}</b> 表内关联</span>
          <span><b>{{ boundaryEdges.length }}</b> 跨表边界</span>
        </div>
      </div>
    </section>

    <div class="topology-workspace">
      <section class="panel topology-canvas-panel">
        <div class="panel-head">
          <div>
            <span>网络视图 · {{ activeSheetTitle }} · {{ viewMode === 'circles' ? '圆形节点' : '关系视图' }}</span>
            <small v-if="viewMode === 'circles'">闭包内圆形节点均匀排布 · 实际逻辑关系轻量互联 · 点击节点查看、编辑或关闭详情</small>
            <small v-else>关系排障视图：{{ layoutGroups.length }} 个分组 · 避障正交走线 · 手机在画布内滑动查看</small>
          </div>
          <div class="topology-view-tools">
            <div class="topology-view-toggle" role="group" aria-label="拓扑呈现方式">
              <button type="button" :class="{ active: viewMode === 'circles' }" @click="viewMode = 'circles'">圆形节点</button>
              <button type="button" :class="{ active: viewMode === 'graph' }" @click="viewMode = 'graph'">关系视图</button>
            </div>
            <div v-if="viewMode === 'graph'" class="topology-legend topology-relation-legend">
              <span v-for="(color, key) in relationColors" :key="key">
                <i class="topology-legend-line" :style="{ background: color }" />{{ relationLabels[key] || key }}
              </span>
            </div>
          </div>
        </div>

        <div v-if="!sheetNodes.length" class="topology-empty">
          <el-icon :size="40"><Connection /></el-icon>
          <b>当前场所还没有拓扑节点</b>
          <p>通过“新增节点”登记设备、传感器、PLC 或网关，或使用“导入配置”恢复整套设备网络。旧设备列表已移除，设备网络统一由拓扑与配置导入导出管理。</p>
          <div class="topology-empty-actions">
            <el-button v-if="canManage" type="primary" :icon="Plus" @click="openCreateNode">新增节点</el-button>
            <el-button v-if="canManage" :icon="Upload" @click="triggerImport">导入设备网络配置</el-button>
          </div>
        </div>

        <div v-else-if="viewMode === 'circles'" class="topology-circle-view">
          <section
            v-for="group in layoutGroups"
            :key="group.id"
            class="topology-circle-closure"
            :class="{
              'topology-circle-closure--unassigned': group.kind === 'UNASSIGNED',
              active: Boolean(group.scenarioId && group.scenarioId === selectedScenarioId),
            }"
            :style="{ '--closure-color': group.color }"
            :data-group-id="group.id"
            :data-testid="group.kind === 'SCENARIO' ? 'topology-closure' : 'topology-unassigned-group'"
          >
            <header class="topology-circle-closure-head" @click="activeSheetId === 'overview' && group.scenarioId && selectScenario(group.scenarioId)">
              <div>
                <span><i />{{ group.name }}</span>
                <small>{{ groupDescription(group) }}</small>
              </div>
              <div class="topology-circle-closure-meta">
                <b>{{ group.nodeIds.length }}</b> 节点
                <span>{{ groupRelationCount(group) }} 项表内关联</span>
              </div>
            </header>
            <TopologyCircleGraph
              :group-id="group.id"
              :nodes="groupNodes(group)"
              :edges="edges"
              :selected-node-id="selectedNodeId"
              :color="group.color"
              :node-kind-labels="nodeKindLabels"
              :status-labels="statusLabels"
              :preview-mode-labels="previewModeLabels"
              :relation-colors="relationColors"
              :relation-labels="relationLabels"
              @select="openNodeDrawer"
            />
          </section>
        </div>

        <div v-else class="topology-canvas-scroll">
          <div class="topology-canvas" :style="{ width: `${canvasSize.width}px`, height: `${canvasSize.height}px` }">
            <div
              v-for="group in layoutGroups"
              :key="group.id"
              class="topology-closure"
              :class="{
                'topology-closure--unassigned': group.kind === 'UNASSIGNED',
                active: Boolean(group.scenarioId && group.scenarioId === selectedScenarioId),
              }"
              :style="{
                left: `${group.x}px`,
                top: `${group.y}px`,
                width: `${group.width}px`,
                height: `${group.height}px`,
                '--closure-color': group.color,
              }"
              :data-group-id="group.id"
              :data-testid="group.kind === 'SCENARIO' ? 'topology-closure' : 'topology-unassigned-group'"
              @click.stop="group.scenarioId && selectScenario(group.scenarioId)"
            >
              <div class="topology-closure-head">
                <span>
                  <i />
                  {{ group.name }}
                </span>
                <small>{{ group.nodeIds.length }} 节点</small>
              </div>
              <span v-if="group.kind === 'UNASSIGNED'" class="topology-closure-hint">未声明场景 · 按连通关系独立成组</span>
            </div>

            <svg class="topology-edges" :width="canvasSize.width" :height="canvasSize.height" aria-hidden="true">
              <g
                v-for="line in edgeLines"
                :key="line.edge.id"
                class="topology-edge-group"
                :class="{ selected: line.edge.id === selectedEdgeId }"
                :data-edge-id="line.edge.id"
                @click.stop="selectEdge(line.edge.id)"
              >
                <path :d="line.path" class="topology-edge-hit" />
                <path :d="line.path" class="topology-trace-shadow" />
                <path :d="line.path" class="topology-edge-line" :class="{ dashed: line.dashed, 'cross-group': line.crossGroup }" :style="{ stroke: line.color }" />
                <circle v-for="(point, index) in line.bends" :key="`${line.edge.id}-via-${index}`" :cx="point.x" :cy="point.y" r="3.4" class="topology-edge-via" :style="{ fill: line.color }" />
                <text :x="line.mx" :y="line.my" class="topology-edge-label" :style="{ fill: line.color }" text-anchor="middle">
                  {{ relationLabels[line.edge.relationType] || line.edge.relationType }}
                </text>
              </g>
            </svg>

            <div
              v-for="item in nodeLayout"
              :key="item.node.id"
              class="topology-node"
              :class="{
                selected: item.node.id === selectedNodeId,
                'scenario-member': scenarioHighlight.has(item.node.id),
                'scenario-dim': scenarioHighlight.size > 0 && !scenarioHighlight.has(item.node.id),
              }"
              :style="{ left: `${item.x}px`, top: `${item.y}px`, '--node-accent': nodeAccent(item.node.id) }"
              :data-node-id="item.node.id"
              :data-group-id="nodeGroup.get(item.node.id)?.id || ''"
              role="button"
              tabindex="0"
              :aria-label="`${nodeKindLabels[item.node.nodeKind] || item.node.nodeKind} ${item.node.displayName}`"
              @pointerdown="onNodePointerDown($event, item.node)"
              @keydown.enter="openNodeDrawer(item.node)"
            >
              <div class="topology-node-head">
                <span class="topology-node-kind"><i class="topology-node-station" />{{ nodeKindLabels[item.node.nodeKind] || item.node.nodeKind }}</span>
                <i class="topology-dot" :class="item.node.status" />
              </div>
              <b class="topology-node-name">{{ item.node.displayName }}</b>
              <span class="topology-node-meta">
                {{ statusLabel(item.node.status) }} · {{ item.node.protocol || previewModeLabels[item.node.previewMode] || '未配置协议' }}
              </span>
              <span v-if="item.node.remark" class="topology-node-remark">{{ item.node.remark }}</span>
              <span v-if="item.node.previewMode !== 'NONE'" class="topology-node-preview-tag">
                <el-icon><VideoCamera v-if="item.node.previewMode === 'VIDEO' || item.node.previewMode === 'BOTH'" /><DataLine v-else /></el-icon>
                {{ previewModeLabels[item.node.previewMode] }}
              </span>
            </div>
          </div>
        </div>

        <div v-if="boundaryEdges.length" class="topology-boundary-strip">
          <div class="topology-boundary-head">
            <b>跨表边界关联</b>
            <span>{{ boundaryEdges.length }} 条 · 当前分表不绘制，点击回到总览定位</span>
          </div>
          <div class="topology-boundary-list">
            <button v-for="edge in boundaryEdges" :key="edge.id" type="button" class="topology-boundary-item" @click="focusBoundaryEdge(edge)">
              <i :style="{ background: relationColors[edge.relationType] || relationColors.CUSTOM }" />
              <div>
                <b>{{ nodeName(edge.sourceNodeId) }} → {{ nodeName(edge.targetNodeId) }}</b>
                <small>{{ relationLabels[edge.relationType] || edge.relationType }} · {{ nodeScenarioLabel(edge.sourceNodeId) }} ↔ {{ nodeScenarioLabel(edge.targetNodeId) }}</small>
              </div>
            </button>
          </div>
        </div>
      </section>

      <aside class="panel topology-inspector">
        <template v-if="selectedEdge">
          <div class="panel-head">
            <div><span>关联详情</span><small>{{ relationLabels[selectedEdge.relationType] || selectedEdge.relationType }}</small></div>
            <el-tag effect="plain">{{ directionLabels[selectedEdge.direction] || selectedEdge.direction }}</el-tag>
          </div>
          <div class="topology-inspector-body">
            <div class="topology-kv"><span>起点</span><b>{{ nodeName(selectedEdge.sourceNodeId) }}</b></div>
            <div class="topology-kv"><span>终点</span><b>{{ nodeName(selectedEdge.targetNodeId) }}</b></div>
            <div class="topology-kv"><span>关系</span><b>{{ relationLabels[selectedEdge.relationType] || selectedEdge.relationType }}</b></div>
            <div class="topology-kv"><span>备注</span><b>{{ selectedEdge.remark || '无' }}</b></div>
            <div class="topology-inspector-actions">
              <el-button size="small" @click="selectNode(selectedEdge.sourceNodeId)">查看起点</el-button>
              <el-button size="small" @click="selectNode(selectedEdge.targetNodeId)">查看终点</el-button>
              <el-button v-if="canManage" size="small" type="danger" plain :icon="Delete" @click="deleteEdge(selectedEdge.id)">删除关联</el-button>
            </div>
          </div>
        </template>

        <template v-else-if="selectedNode">
          <div class="panel-head">
            <div>
              <span>{{ selectedNode.displayName }}</span>
              <small>{{ nodeKindLabels[selectedNode.nodeKind] || selectedNode.nodeKind }} · {{ refTypeLabels[selectedNode.refType] || selectedNode.refType }}{{ selectedNode.refType !== 'VIRTUAL' ? ` ${selectedNode.refId}` : '' }}</small>
            </div>
            <el-tag :type="statusTagType(selectedNode.status)">{{ statusLabel(selectedNode.status) }}</el-tag>
          </div>

          <div v-loading="previewLoading" class="topology-inspector-body">
            <div class="topology-inspector-actions">
              <el-button v-if="canManage" size="small" :icon="EditPen" @click="openEditNode">编辑节点</el-button>
              <el-button v-if="canManage" size="small" :icon="Link" @click="openCreateEdge(selectedNode.id)">建立关联</el-button>
              <el-button size="small" @click="clearSelection">返回总览</el-button>
            </div>

            <div class="topology-kv"><span>协议 / 预览</span><b>{{ selectedNode.protocol || '—' }} · {{ previewModeLabels[selectedNode.previewMode] || selectedNode.previewMode }}</b></div>
            <div v-if="selectedNode.areaId" class="topology-kv"><span>区域</span><b>{{ selectedNode.areaId }}</b></div>
            <div class="topology-kv"><span>运维备注</span><b>{{ selectedNode.remark || '无' }}</b></div>

            <section class="topology-subsection">
              <div class="topology-subhead"><b>节点预览</b><span>视频 / 遥测</span></div>
              <div v-if="activePreview?.video" class="topology-video-block">
                <div class="topology-video-meta">
                  <div>
                    <b>{{ activePreview.video.channelName || activePreview.video.name }}</b>
                    <small>{{ activePreview.video.protocol }} · 频道 {{ activePreview.video.channelCode || '—' }} · {{ statusLabel(activePreview.video.channelStatus || activePreview.video.status) }}</small>
                  </div>
                  <el-button
                    v-if="activePreview.permissions.video && activePreview.video.channelId"
                    size="small"
                    type="primary"
                    :icon="VideoCamera"
                    :loading="startingVideo"
                    @click="startVideo"
                  >{{ playlistUrl ? '重连视频' : '打开视频预览' }}</el-button>
                </div>
                <HlsPlayer v-if="playlistUrl" :src="playlistUrl" @recreate="startVideo" />
                <p v-else-if="!activePreview.permissions.video" class="topology-hint">当前账号没有该场所的视频预览权限。</p>
                <p v-else-if="!activePreview.video.channelId" class="topology-hint">该设备尚未配置频道，无法建立 HLS 预览。</p>
                <p v-else class="topology-hint">点击“打开视频预览”建立 HLS 会话，按需拉流。</p>
              </div>

              <div v-if="activePreview?.telemetry" class="topology-telemetry">
                <div class="topology-telemetry-head">
                  <b>{{ activePreview.telemetry.displayName }}</b>
                  <el-tag size="small" effect="plain">{{ activePreview.telemetry.sourceType }} v{{ activePreview.telemetry.sourceTypeVersion }}</el-tag>
                </div>
                <div v-if="!activePreview.telemetry.points.length" class="topology-hint">该数据源尚未声明测点。</div>
                <div v-else class="topology-telemetry-list">
                  <div v-for="point in activePreview.telemetry.points" :key="point.id" class="topology-telemetry-row">
                    <div>
                      <b>{{ point.displayName }}</b>
                      <small>{{ point.code }} · {{ point.dataType }}</small>
                    </div>
                    <div class="topology-telemetry-value">
                      <b>{{ telemetryValue(point) }}</b>
                      <small v-if="point.latest">{{ point.latest.quality }} · {{ formatDateTime(point.latest.observedAt) }}</small>
                      <small v-else>暂无样本</small>
                    </div>
                  </div>
                </div>
              </div>

              <div v-if="!activePreview?.video && !activePreview?.telemetry" class="topology-hint">
                <template v-if="selectedNode.refType === 'VIRTUAL'">虚拟节点用于表达工艺/逻辑关联，不直接提供视频或遥测预览。</template>
                <template v-else>当前没有可用的视频或遥测预览数据；请检查节点引用、权限或 Source 配置。</template>
              </div>
            </section>

            <section class="topology-subsection">
              <div class="topology-subhead"><b>关联节点</b><span>{{ activePreview?.edges.length ?? 0 }}</span></div>
              <div v-if="!activePreview?.edges?.length" class="topology-hint">该节点尚未建立关联。</div>
              <button
                v-for="edge in activePreview?.edges || []"
                :key="edge.edgeId"
                type="button"
                class="topology-related-item"
                @click="selectNode(edge.peerNodeId)"
              >
                <el-icon><Link /></el-icon>
                <div>
                  <b>{{ edge.peerName }}</b>
                  <small>{{ relationLabels[edge.relationType] || edge.relationType }}{{ edge.remark ? ` · ${edge.remark}` : '' }}</small>
                </div>
              </button>
            </section>

            <section class="topology-subsection">
              <div class="topology-subhead"><b>所属场景</b><span>{{ activePreview?.scenarios.length ?? 0 }}</span></div>
              <div v-if="!activePreview?.scenarios?.length" class="topology-hint">该节点尚未归入任何场景闭包。</div>
              <div v-else class="topology-scenario-chips">
                <button
                  v-for="scenario in activePreview?.scenarios || []"
                  :key="scenario.scenarioId"
                  type="button"
                  class="topology-scenario-chip"
                  :class="{ active: scenario.scenarioId === selectedScenarioId }"
                  @click="selectScenario(scenario.scenarioId)"
                >
                  <i :style="{ background: scenario.color }" />
                  {{ scenario.name }}
                </button>
              </div>
            </section>
          </div>
        </template>

        <template v-else>
          <div class="panel-head">
            <div>
              <span>{{ activeSheetId === 'overview' ? '网络总览' : '分表总览' }}</span>
              <small>{{ activeSheetId === 'overview' ? (graph?.generatedAt ? formatDateTime(graph.generatedAt) : '等待加载') : activeSheetTitle }}</small>
            </div>
            <el-tag effect="plain">{{ activeSheetId === 'overview' ? `${scenarios.length} 场景` : `${sheetNodes.length} 节点` }}</el-tag>
          </div>
          <div class="topology-inspector-body">
            <div class="topology-stat-grid">
              <template v-if="activeSheetId === 'overview'">
                <div><span>节点</span><b>{{ nodes.length }}</b></div>
                <div><span>关联</span><b>{{ edges.length }}</b></div>
                <div><span>场景闭包</span><b>{{ scenarios.length }}</b></div>
                <div><span>连接器</span><b>{{ connectors.length }}</b></div>
              </template>
              <template v-else>
                <div><span>本表节点</span><b>{{ sheetNodes.length }}</b></div>
                <div><span>表内关联</span><b>{{ sheetEdges.length }}</b></div>
                <div><span>跨表边界</span><b>{{ boundaryEdges.length }}</b></div>
                <div><span>关联闭包</span><b>{{ activeScenario?.linkedScenarioIds?.length || 0 }}</b></div>
              </template>
            </div>

            <section class="topology-subsection">
              <div class="topology-subhead"><b>场景闭包分表</b><span>点击切换分表</span></div>
              <div v-if="!scenarios.length" class="topology-hint">尚未建立场景闭包。场景用于把关联节点组成一个工艺/运维闭包，并支持闭包之间建立关联。</div>
              <button
                v-for="item in scenarios"
                :key="item.id"
                type="button"
                class="topology-scenario-item"
                :class="{ active: activeSheetId === `scenario:${item.id}` }"
                @click="selectScenario(item.id)"
              >
                <i :style="{ background: item.color }" />
                <div>
                  <b>{{ item.name }}</b>
                  <small>{{ item.nodeIds.length }} 个节点<template v-if="item.linkedScenarioIds?.length"> · 关联 {{ item.linkedScenarioIds.length }} 个场景</template></small>
                  <p v-if="item.remark">{{ item.remark }}</p>
                </div>
                <el-tag size="small" effect="plain">{{ activeSheetId === `scenario:${item.id}` ? '当前分表' : '打开' }}</el-tag>
              </button>
              <div v-if="selectedScenario && canManage" class="topology-inspector-actions">
                <el-button size="small" :icon="EditPen" @click="openEditScenario(selectedScenario)">编辑场景</el-button>
                <el-button size="small" type="danger" plain @click="disableScenario(selectedScenario)">停用场景</el-button>
              </div>
            </section>

            <section class="topology-subsection">
              <div class="topology-subhead"><b>场景关联</b><span>{{ scenarioLinks.length }}</span></div>
              <div v-if="!scenarioLinks.length" class="topology-hint">场景之间尚未建立关联。关联后的场景会共同参与异常影响分析。</div>
              <div v-for="link in scenarioLinks" :key="link.id" class="topology-link-row">
                <div>
                  <b>{{ scenarioName(link.sourceScenarioId) }} ↔ {{ scenarioName(link.targetScenarioId) }}</b>
                  <small>{{ relationLabels[link.relationType] || link.relationType }}{{ link.remark ? ` · ${link.remark}` : '' }}</small>
                </div>
                <el-button v-if="canManage" text size="small" :icon="Delete" @click="deleteScenarioLink(link)" />
              </div>
            </section>

            <section class="topology-subsection">
              <div class="topology-subhead"><b>运维说明</b><span>设备网络</span></div>
              <p class="topology-hint">
                设备、传感器、PLC、网关与连接器都作为拓扑节点管理；节点之间的物理、工艺、控制与依赖关系通过关联边和备注表达。
                整套设备网络配置可一键导出为 JSON，并在另一套系统导入恢复。旧“设备列表”页面已移除。
              </p>
            </section>
          </div>
        </template>
      </aside>
    </div>

    <!-- 节点对话框 -->
    <el-dialog v-model="nodeDialog" :title="nodeMode === 'create' ? '新增拓扑节点' : '编辑拓扑节点'" width="560px" destroy-on-close>
      <el-form label-position="top">
        <el-form-item v-if="nodeMode === 'create'" label="所属场所">
          <el-select v-model="nodeForm.siteId" style="width: 100%">
            <el-option v-for="site in sites" :key="site.id" :label="site.name" :value="site.id" />
          </el-select>
        </el-form-item>
        <el-form-item label="节点名称">
          <el-input v-model="nodeForm.displayName" maxlength="120" placeholder="例如：反应釜区气体传感器" />
        </el-form-item>
        <div class="topology-form-grid">
          <el-form-item label="节点类型">
            <el-select v-model="nodeForm.nodeKind" :disabled="nodeMode === 'edit'" style="width: 100%">
              <el-option v-for="(label, value) in nodeKindLabels" :key="value" :label="label" :value="value" />
            </el-select>
          </el-form-item>
          <el-form-item label="引用类型">
            <el-select v-model="nodeForm.refType" :disabled="nodeMode === 'edit'" style="width: 100%">
              <el-option v-for="(label, value) in refTypeLabels" :key="value" :label="label" :value="value" />
            </el-select>
          </el-form-item>
        </div>
        <el-form-item v-if="nodeMode === 'create' && nodeForm.refType !== 'VIRTUAL'" :label="`引用 ${refTypeLabels[nodeForm.refType]} ID`">
          <el-input v-model="nodeForm.refId" maxlength="128" placeholder="输入已存在的设备 / Source / 连接器 ID" />
        </el-form-item>
        <div class="topology-form-grid">
          <el-form-item label="协议（可选）">
            <el-input v-model="nodeForm.protocol" maxlength="64" placeholder="如 modbus_tcp / rtsp" />
          </el-form-item>
          <el-form-item label="预览方式">
            <el-select v-model="nodeForm.previewMode" style="width: 100%">
              <el-option v-for="(label, value) in previewModeLabels" :key="value" :label="label" :value="value" />
            </el-select>
          </el-form-item>
        </div>
        <el-form-item label="区域 ID（可选）">
          <el-input v-model="nodeForm.areaId" maxlength="128" placeholder="所属区域 ID，需与场所匹配" />
        </el-form-item>
        <el-form-item label="运维备注（说明关联与用途）">
          <el-input v-model="nodeForm.remark" type="textarea" :rows="3" maxlength="500" show-word-limit placeholder="例如：与反应釜温度传感器共址，供电来自同一控制柜" />
        </el-form-item>
      </el-form>
      <template #footer>
        <el-button @click="nodeDialog = false">取消</el-button>
        <el-button type="primary" :loading="saving" @click="saveNode">{{ nodeMode === 'create' ? '创建节点' : '保存修改' }}</el-button>
      </template>
    </el-dialog>

    <!-- 关联边对话框 -->
    <el-dialog v-model="edgeDialog" title="建立节点关联" width="560px" destroy-on-close>
      <el-form label-position="top">
        <el-form-item label="起点节点">
          <el-select v-model="edgeForm.sourceNodeId" filterable style="width: 100%">
            <el-option v-for="node in nodes" :key="node.id" :label="`${node.displayName}（${nodeKindLabels[node.nodeKind] || node.nodeKind}）`" :value="node.id" />
          </el-select>
        </el-form-item>
        <el-form-item label="终点节点">
          <el-select v-model="edgeForm.targetNodeId" filterable style="width: 100%">
            <el-option v-for="node in nodes" :key="node.id" :label="`${node.displayName}（${nodeKindLabels[node.nodeKind] || node.nodeKind}）`" :value="node.id" />
          </el-select>
        </el-form-item>
        <div class="topology-form-grid">
          <el-form-item label="关联类型">
            <el-select v-model="edgeForm.relationType" style="width: 100%">
              <el-option v-for="(label, value) in relationLabels" :key="value" :label="label" :value="value" />
            </el-select>
          </el-form-item>
          <el-form-item label="方向">
            <el-select v-model="edgeForm.direction" style="width: 100%">
              <el-option v-for="(label, value) in directionLabels" :key="value" :label="label" :value="value" />
            </el-select>
          </el-form-item>
        </div>
        <el-form-item label="关联备注">
          <el-input v-model="edgeForm.remark" type="textarea" :rows="3" maxlength="500" show-word-limit placeholder="说明两个节点为什么关联，例如：同一反应釜的进气与压力监测" />
        </el-form-item>
      </el-form>
      <template #footer>
        <el-button @click="edgeDialog = false">取消</el-button>
        <el-button type="primary" :loading="saving" @click="saveEdge">建立关联</el-button>
      </template>
    </el-dialog>

    <!-- 场景对话框 -->
    <el-dialog v-model="scenarioDialog" :title="scenarioMode === 'create' ? '新建场景闭包' : '编辑场景闭包'" width="640px" destroy-on-close>
      <el-form label-position="top">
        <div class="topology-form-grid">
          <el-form-item label="场景名称">
            <el-input v-model="scenarioForm.name" maxlength="120" placeholder="例如：反应釜区工艺闭包" />
          </el-form-item>
          <el-form-item label="标识颜色">
            <el-input v-model="scenarioForm.color" maxlength="7" placeholder="#2f7d6d" />
          </el-form-item>
        </div>
        <el-form-item label="区域 ID（可选）">
          <el-input v-model="scenarioForm.areaId" maxlength="128" />
        </el-form-item>
        <el-form-item label="场景备注">
          <el-input v-model="scenarioForm.remark" type="textarea" :rows="2" maxlength="500" show-word-limit />
        </el-form-item>
        <el-form-item :label="`闭包成员节点（${scenarioForm.nodeIds.length}）`">
          <el-checkbox-group v-model="scenarioForm.nodeIds" class="topology-node-checklist">
            <el-checkbox v-for="node in nodes" :key="node.id" :value="node.id">
              {{ node.displayName }} · {{ nodeKindLabels[node.nodeKind] || node.nodeKind }}
            </el-checkbox>
          </el-checkbox-group>
        </el-form-item>
      </el-form>
      <template #footer>
        <el-button @click="scenarioDialog = false">取消</el-button>
        <el-button type="primary" :loading="saving" @click="saveScenario">{{ scenarioMode === 'create' ? '创建场景' : '保存修改' }}</el-button>
      </template>
    </el-dialog>

    <!-- 场景关联对话框 -->
    <el-dialog v-model="scenarioLinkDialog" title="建立场景关联" width="560px" destroy-on-close>
      <el-form label-position="top">
        <el-form-item label="源场景">
          <el-select v-model="scenarioLinkForm.sourceScenarioId" style="width: 100%">
            <el-option v-for="item in scenarios" :key="item.id" :label="item.name" :value="item.id" />
          </el-select>
        </el-form-item>
        <el-form-item label="目标场景">
          <el-select v-model="scenarioLinkForm.targetScenarioId" style="width: 100%">
            <el-option v-for="item in scenarios" :key="item.id" :label="item.name" :value="item.id" />
          </el-select>
        </el-form-item>
        <div class="topology-form-grid">
          <el-form-item label="关联类型">
            <el-select v-model="scenarioLinkForm.relationType" style="width: 100%">
              <el-option v-for="(label, value) in relationLabels" :key="value" :label="label" :value="value" />
            </el-select>
          </el-form-item>
          <el-form-item label="方向">
            <el-select v-model="scenarioLinkForm.direction" style="width: 100%">
              <el-option v-for="(label, value) in directionLabels" :key="value" :label="label" :value="value" />
            </el-select>
          </el-form-item>
        </div>
        <el-form-item label="关联备注">
          <el-input v-model="scenarioLinkForm.remark" type="textarea" :rows="2" maxlength="500" show-word-limit />
        </el-form-item>
      </el-form>
      <template #footer>
        <el-button @click="scenarioLinkDialog = false">取消</el-button>
        <el-button type="primary" :loading="saving" @click="saveScenarioLink">建立场景关联</el-button>
      </template>
    </el-dialog>

    <!-- 连接器网关对话框 -->
    <el-dialog v-model="connectorDialog" title="工业连接器网关" width="980px" destroy-on-close class="topology-connector-dialog" @closed="clearOneTimeSecret">
      <div v-loading="connectorLoading" class="connector-layout">
        <section class="connector-list">
          <div class="connector-list-head">
            <b>连接器实例</b>
            <el-button v-if="canConnectorManage" size="small" type="primary" :icon="Plus" @click="openCreateConnectorForm">新建</el-button>
          </div>
          <div v-if="!connectors.length" class="topology-hint">
            尚未创建连接器实例。连接器是协议无关网关的实例配置，可对接 Modbus TCP、OPC UA、MQTT、BACnet/IP、IEC 104、PROFINET、ONVIF/RTSP 等协议。
          </div>
          <button
            v-for="item in connectors"
            :key="item.id"
            type="button"
            class="connector-list-item"
            :class="{ active: item.id === selectedConnectorId }"
            @click="selectConnector(item.id)"
          >
            <div>
              <b>{{ item.displayName }}</b>
              <small>{{ item.connectorName || item.connectorId }} · {{ item.siteId }}</small>
            </div>
            <el-tag size="small" :type="statusTagType(item.status)">{{ statusLabel(item.status) }}</el-tag>
          </button>
        </section>

        <section class="connector-detail">
          <template v-if="connectorFormVisible">
            <div class="connector-detail-head">
              <b>{{ connectorEditId ? '编辑连接器实例' : '新建连接器实例' }}</b>
              <el-button size="small" @click="connectorFormVisible = false">返回详情</el-button>
            </div>
            <el-form label-position="top">
              <div class="topology-form-grid">
                <el-form-item label="连接器类型">
                  <el-select v-model="connectorForm.connectorId" :disabled="Boolean(connectorEditId)" style="width: 100%">
                    <el-option v-for="type in connectorTypes" :key="type.connectorId" :label="`${type.displayName} (${type.connectorId})`" :value="type.connectorId" />
                  </el-select>
                </el-form-item>
                <el-form-item label="实例名称">
                  <el-input v-model="connectorForm.displayName" maxlength="120" placeholder="例如：1# 反应釜 Modbus 网关" />
                </el-form-item>
              </div>
              <div class="topology-form-grid">
                <el-form-item label="所属场所">
                  <el-select v-model="connectorForm.siteId" style="width: 100%">
                    <el-option v-for="site in sites" :key="site.id" :label="site.name" :value="site.id" />
                  </el-select>
                </el-form-item>
                <el-form-item label="区域 ID（可选）">
                  <el-input v-model="connectorForm.areaId" maxlength="128" />
                </el-form-item>
              </div>
              <div class="topology-form-grid">
                <el-form-item label="关联 Source ID（可选）">
                  <el-input v-model="connectorForm.sourceId" maxlength="128" />
                </el-form-item>
                <el-form-item label="关联设备 ID（可选）">
                  <el-input v-model="connectorForm.deviceId" maxlength="128" />
                </el-form-item>
              </div>
              <el-form-item label="连接配置 JSON（不得包含密码、Token、密钥等敏感字段）">
                <el-input v-model="connectorForm.configText" type="textarea" :rows="6" spellcheck="false" placeholder='{"host":"192.168.1.10","port":502,"unitId":1}' />
              </el-form-item>
              <el-form-item label="点位映射 JSON（可选，对象或数组）">
                <el-input v-model="connectorForm.pointMappingText" type="textarea" :rows="4" spellcheck="false" placeholder='[{"code":"temp","address":40001}]' />
              </el-form-item>
              <div class="topology-inspector-actions">
                <el-button type="primary" :loading="saving" @click="saveConnector">{{ connectorEditId ? '保存连接器' : '创建连接器' }}</el-button>
                <el-button :loading="probing" @click="probeConnector()">探测适配器</el-button>
              </div>
            </el-form>
            <el-alert v-if="probeResult" type="success" :closable="false" show-icon title="适配器探测结果" :description="`状态 ${String(probeResult.status || '—')} · 探测模式 ${String(probeResult.probeMode || '—')} · 可达性 ${String(probeResult.reachability || '—')}`" />
          </template>

          <template v-else-if="connectorDetail">
            <div class="connector-detail-head">
              <div>
                <b>{{ connectorDetail.connector.displayName }}</b>
                <small>{{ connectorDetail.connector.connectorName }} · {{ connectorDetail.connector.connectorId }} · {{ connectorDetail.connector.siteId }}</small>
              </div>
              <div class="topology-inspector-actions">
                <el-button v-if="canConnectorManage" size="small" :icon="EditPen" @click="openEditConnectorForm(connectorDetail.connector)">编辑</el-button>
                <el-button v-if="canConnectorManage" size="small" :loading="probing" @click="probeConnector(connectorDetail.connector.connectorId)">探测</el-button>
                <el-button v-if="canConnectorManage" size="small" type="danger" plain :icon="Delete" @click="deleteConnector(connectorDetail.connector)">删除</el-button>
              </div>
            </div>

            <div class="topology-kv"><span>状态</span><b><el-tag size="small" :type="statusTagType(connectorDetail.connector.status)">{{ statusLabel(connectorDetail.connector.status) }}</el-tag></b></div>
            <div class="topology-kv"><span>关联 Source / 设备</span><b>{{ connectorDetail.connector.sourceId || '—' }} / {{ connectorDetail.connector.deviceId || '—' }}</b></div>
            <div class="topology-kv"><span>最近错误码</span><b>{{ connectorDetail.connector.lastErrorCode || '无' }}</b></div>
            <div class="topology-kv"><span>最近在线</span><b>{{ connectorDetail.connector.lastSeenAt ? formatDateTime(connectorDetail.connector.lastSeenAt) : '—' }}</b></div>

            <div class="topology-subsection">
              <div class="topology-subhead"><b>连接配置</b><span>敏感字段已隔离</span></div>
              <pre class="connector-json">{{ JSON.stringify(connectorDetail.connector.config || {}, null, 2) }}</pre>
            </div>

            <div v-if="canConnectorManage" class="topology-subsection">
              <div class="topology-subhead"><b>健康状态上报</b><span>运维/适配器回写</span></div>
              <div class="topology-form-grid">
                <el-select v-model="healthForm.status" style="width: 100%">
                  <el-option v-for="(label, value) in statusLabels" :key="value" :label="label" :value="value" />
                </el-select>
                <el-input v-model="healthForm.lastErrorCode" maxlength="64" placeholder="错误码（可选）" />
              </div>
              <div class="topology-inspector-actions">
                <el-button size="small" type="primary" :loading="saving" @click="saveConnectorHealth">更新健康状态</el-button>
              </div>
            </div>

            <el-alert v-if="probeResult" type="success" :closable="false" show-icon title="适配器探测结果" :description="`状态 ${String(probeResult.status || '—')} · 探测模式 ${String(probeResult.probeMode || '—')} · 可达性 ${String(probeResult.reachability || '—')}`" />

            <div class="topology-subsection">
              <div class="topology-subhead"><b>连接器凭据</b><span>root 专用 · 密文存储</span></div>
              <el-alert v-if="!auth.isRoot" type="info" :closable="false" show-icon title="仅应用 root 可管理连接器凭据" description="凭据以 AES-256-GCM 密文保存在 fg-data，新密钥只在创建或轮换的当次响应返回。" />
              <template v-else>
                <el-alert v-if="oneTimeSecret" type="warning" :closable="false" show-icon title="一次性密钥：仅本次显示，请立即保存">
                  <div class="connector-secret-box">
                    <code>{{ oneTimeSecret.secret }}</code>
                    <el-button size="small" :icon="CopyDocument" @click="copySecret">复制</el-button>
                  </div>
                  <small>该密钥不会进入日志、审计、WebSocket 或后续查询，关闭后将无法再次读取。</small>
                </el-alert>
                <div class="topology-form-grid">
                  <el-input v-model="credentialType" maxlength="32" placeholder="凭据类型，如 PROTOCOL" />
                  <el-input v-model="credentialSecret" type="password" show-password placeholder="自定义密钥（留空则自动生成）" />
                </div>
                <div class="topology-inspector-actions">
                  <el-button size="small" type="primary" :loading="saving" :icon="Plus" @click="createCredential">创建凭据</el-button>
                  <el-button size="small" :loading="saving" @click="rotateCredential">轮换凭据</el-button>
                </div>
                <div v-if="!connectorDetail.credentials.length" class="topology-hint">该连接器尚未配置凭据。</div>
                <div v-for="credential in connectorDetail.credentials" :key="credential.credentialId" class="topology-link-row">
                  <div>
                    <b>{{ credential.credentialType }}</b>
                    <small>{{ credential.credentialId }} · {{ credential.status }} · {{ formatDateTime(credential.createdAt) }}</small>
                  </div>
                  <el-button v-if="credential.status === 'ACTIVE'" size="small" type="danger" plain @click="disableCredential(credential.credentialId)">停用</el-button>
                </div>
              </template>
            </div>
          </template>

          <template v-else>
            <div class="connector-empty">
              <el-icon :size="34"><Cpu /></el-icon>
              <b>选择或新建一个连接器实例</b>
              <p>fg-discovery 作为协议无关设备网关运行，不内置任何特定业务协议；连接器配置通过适配器契约完成探测与接入。真实厂商协议矩阵仍需在独立环境验证。</p>
              <el-button v-if="canConnectorManage" type="primary" :icon="Plus" @click="openCreateConnectorForm">新建连接器</el-button>
            </div>
          </template>
        </section>
      </div>
    </el-dialog>

    <el-drawer v-model="nodeDrawerOpen" class="node-detail-drawer" size="min(460px, 100vw)" :with-header="false">
      <template v-if="selectedNode">
        <header class="node-drawer-head">
          <div>
            <small>NODE / {{ selectedNode.nodeKind }}</small>
            <h3>{{ selectedNode.displayName }}</h3>
            <span>{{ selectedNode.protocol || '未配置协议' }} · {{ nodeScenarioLabel(selectedNode.id) }}</span>
          </div>
          <button type="button" class="node-drawer-close" aria-label="关闭查看" @click="nodeDrawerOpen = false">×</button>
        </header>

        <div class="node-drawer-body">
          <div class="node-drawer-status">
            <el-tag :type="statusTagType(selectedNode.status)" effect="plain">{{ statusLabel(selectedNode.status) }}</el-tag>
            <el-tag effect="plain">{{ nodeKindLabels[selectedNode.nodeKind] || selectedNode.nodeKind }}</el-tag>
            <el-tag effect="plain">{{ previewModeLabels[selectedNode.previewMode] || selectedNode.previewMode }}</el-tag>
          </div>

          <template v-if="nodeDrawerMode === 'view'">
            <section class="node-drawer-section">
              <div class="node-drawer-section-head"><b>基本信息</b><span>只读</span></div>
              <div class="node-drawer-fields">
                <div><span>节点 ID</span><b>{{ selectedNode.id }}</b></div>
                <div><span>区域</span><b>{{ selectedNode.areaId || '—' }}</b></div>
                <div><span>引用类型</span><b>{{ refTypeLabels[selectedNode.refType] || selectedNode.refType }}</b></div>
                <div><span>引用 ID</span><b>{{ selectedNode.refId || '—' }}</b></div>
                <div><span>协议</span><b>{{ selectedNode.protocol || '—' }}</b></div>
                <div><span>关联数</span><b>{{ nodeDrawerEdges.length }}</b></div>
              </div>
              <p class="node-drawer-remark">{{ selectedNode.remark || '暂无运维备注。' }}</p>
            </section>

            <section class="node-drawer-section">
              <div class="node-drawer-section-head"><b>实时预览</b><span>{{ previewLoading ? '加载中' : '最新数据' }}</span></div>
              <div v-if="activePreview?.video" class="node-drawer-video">
                <div>
                  <b>{{ activePreview.video.channelName || activePreview.video.name }}</b>
                  <small>{{ activePreview.video.protocol }} · {{ activePreview.video.channelCode || '—' }} · {{ statusLabel(activePreview.video.channelStatus || activePreview.video.status) }}</small>
                </div>
                <el-button v-if="activePreview.permissions.video && activePreview.video.channelId" size="small" type="primary" :loading="startingVideo" @click="startVideo">打开视频预览</el-button>
                <HlsPlayer v-if="playlistUrl" :src="playlistUrl" @recreate="startVideo" />
              </div>
              <div v-if="activePreview?.telemetry" class="node-drawer-telemetry">
                <div v-for="point in activePreview.telemetry.points.slice(0, 8)" :key="point.id" class="node-drawer-telemetry-row">
                  <span>{{ point.displayName }}<small>{{ point.code }} · {{ point.dataType }}</small></span>
                  <b>{{ telemetryValue(point) }}</b>
                </div>
              </div>
              <p v-if="!activePreview?.video && !activePreview?.telemetry" class="node-drawer-hint">当前节点没有可用的视频或遥测预览。</p>
            </section>

            <section class="node-drawer-section">
              <div class="node-drawer-section-head"><b>关联节点</b><span>{{ nodeDrawerEdges.length }}</span></div>
              <div v-if="!nodeDrawerEdges.length" class="node-drawer-hint">暂无关联节点。</div>
              <button
                v-for="edge in nodeDrawerEdges"
                :key="edge.id"
                type="button"
                class="node-drawer-related"
                @click="openNodeDrawerById(edge.sourceNodeId === selectedNode.id ? edge.targetNodeId : edge.sourceNodeId)"
              >
                <i :style="{ background: relationColors[edge.relationType] || relationColors.CUSTOM }" />
                <div>
                  <b>{{ edgePeer(edge)?.displayName || '未知节点' }}</b>
                  <small>{{ relationLabels[edge.relationType] || edge.relationType }}{{ edge.remark ? ` · ${edge.remark}` : '' }}</small>
                </div>
              </button>
            </section>

            <section class="node-drawer-section">
              <div class="node-drawer-section-head"><b>所属闭包</b><span>{{ nodeDrawerScenarios.length }}</span></div>
              <div v-if="!nodeDrawerScenarios.length" class="node-drawer-hint">尚未归入场景闭包。</div>
              <div class="node-drawer-scenarios">
                <button v-for="scenario in nodeDrawerScenarios" :key="scenario.id" type="button" @click="selectScenario(scenario.id)">
                  <i :style="{ background: scenario.color }" />{{ scenario.name }}
                </button>
              </div>
            </section>

            <div class="node-drawer-actions">
              <el-button v-if="canManage" type="primary" :icon="EditPen" @click="beginNodeDrawerEdit">编辑信息</el-button>
              <el-button @click="nodeDrawerOpen = false">关闭查看</el-button>
            </div>
          </template>

          <el-form v-else label-position="top" class="node-drawer-form">
            <el-form-item label="节点名称">
              <el-input v-model="nodeDrawerForm.displayName" maxlength="120" show-word-limit />
            </el-form-item>
            <div class="topology-form-grid">
              <el-form-item label="协议">
                <el-input v-model="nodeDrawerForm.protocol" maxlength="64" placeholder="例如 rtsp / modbus" />
              </el-form-item>
              <el-form-item label="预览方式">
                <el-select v-model="nodeDrawerForm.previewMode" style="width: 100%">
                  <el-option v-for="(label, value) in previewModeLabels" :key="value" :label="label" :value="value" />
                </el-select>
              </el-form-item>
            </div>
            <el-form-item label="运维备注">
              <el-input v-model="nodeDrawerForm.remark" type="textarea" :rows="4" maxlength="500" show-word-limit />
            </el-form-item>
            <div class="node-drawer-actions">
              <el-button type="primary" :loading="saving" @click="saveNodeDrawer">保存修改</el-button>
              <el-button @click="cancelNodeDrawerEdit">取消编辑</el-button>
              <el-button @click="nodeDrawerOpen = false">关闭查看</el-button>
            </div>
          </el-form>
        </div>
      </template>
    </el-drawer>
  </div>
</template>
