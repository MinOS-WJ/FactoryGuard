<script setup lang="ts">
import { computed, onBeforeUnmount, onMounted, reactive, ref } from 'vue'
import type { TopologyEdge, TopologyNode } from '../api/types'
import { allocateBondPorts, bondPoint } from '../utils/topologyBondLayout'

const props = defineProps<{
  groupId: string
  nodes: TopologyNode[]
  edges: TopologyEdge[]
  selectedNodeId: string
  color: string
  nodeKindLabels: Record<string, string>
  statusLabels: Record<string, string>
  previewModeLabels: Record<string, string>
  relationColors: Record<string, string>
  relationLabels: Record<string, string>
  dotMode?: boolean
  selectedEdgeId?: string
  relatedNodeIds?: ReadonlySet<string>
}>()

const emit = defineEmits<{ select: [node: TopologyNode] }>()

interface Point { x: number; y: number }
interface DotNodeLayout { node: TopologyNode; center: Point; radius: number }
interface DotRoute {
  edge: TopologyEdge
  path: string
  from: Point
  to: Point
  color: string
  dashed: boolean
  sourceAngle: number
  targetAngle: number
  sourceShell: number
  targetShell: number
}

const root = ref<HTMLDivElement | null>(null)
const size = reactive({ width: 760, height: 320 })
const measured = reactive({ width: 0, height: 0 })
let resizeObserver: ResizeObserver | null = null
const TAU = Math.PI * 2
const CONTROL_FACTOR = 0.32

const compact = computed(() => props.dotMode || props.nodes.length > 6)
const nodeRadius = computed(() => props.dotMode ? 14 : compact.value ? 26 : 34)
const nodeDiameter = computed(() => nodeRadius.value * 2)
const nodeBaseRadius = computed(() => nodeRadius.value + 8)
const canvasWidth = computed(() => Math.max(measured.width || size.width, 320))
const canvasHeight = computed(() => Math.max(measured.height || size.height, 240))

const nodeLayouts = computed<DotNodeLayout[]>(() => {
  const positions = radialPositions(props.nodes.length)
  const width = Math.max(measured.width || size.width, 320)
  const height = Math.max(measured.height || size.height, 240)
  // Keep the SVG viewBox in lockstep with measured content size; otherwise a
  // stale default viewBox can place dots outside the rendered canvas.
  return props.nodes.map((node, index) => ({
    node,
    center: {
      x: (positions[index]?.x ?? 50) / 100 * width,
      y: (positions[index]?.y ?? 50) / 100 * height,
    },
    radius: nodeBaseRadius.value,
  }))
})

const nodeMap = computed(() => new Map(nodeLayouts.value.map((item) => [item.node.id, item])))

const internalEdges = computed(() => {
  const ids = new Set(props.nodes.map((node) => node.id))
  return props.edges.filter((edge) => ids.has(edge.sourceNodeId) && ids.has(edge.targetNodeId))
})

const routes = computed<DotRoute[]>(() => {
  const bondNodes = nodeLayouts.value.map((item) => ({
    id: item.node.id,
    center: item.center,
    radius: item.radius,
  }))
  const bondEdges = internalEdges.value.map((edge) => ({
    id: edge.id,
    sourceNodeId: edge.sourceNodeId,
    targetNodeId: edge.targetNodeId,
  }))
  const geometry = allocateBondPorts(bondNodes, bondEdges)
  const layoutMap = nodeMap.value
  const edgeMap = new Map(internalEdges.value.map((edge) => [edge.id, edge]))
  const result: DotRoute[] = []

  for (const assignment of geometry.assignments) {
    const edge = edgeMap.get(assignment.edgeId)
    if (!edge) continue
    const source = layoutMap.get(edge.sourceNodeId)
    const target = layoutMap.get(edge.targetNodeId)
    if (!source || !target) continue
    const from = bondPoint(
      { id: source.node.id, center: source.center, radius: source.radius },
      assignment.sourceAngle,
      assignment.sourceShell,
    )
    const to = bondPoint(
      { id: target.node.id, center: target.center, radius: target.radius },
      assignment.targetAngle,
      assignment.targetShell,
    )
    const distance = Math.hypot(to.x - from.x, to.y - from.y)
    const control = Math.min(distance * CONTROL_FACTOR, 118)
    const c1 = {
      x: from.x + Math.cos(assignment.sourceAngle) * control,
      y: from.y + Math.sin(assignment.sourceAngle) * control,
    }
    const c2 = {
      x: to.x + Math.cos(assignment.targetAngle) * control,
      y: to.y + Math.sin(assignment.targetAngle) * control,
    }
    result.push({
      edge,
      from,
      to,
      path: `M ${from.x.toFixed(2)} ${from.y.toFixed(2)} C ${c1.x.toFixed(2)} ${c1.y.toFixed(2)} ${c2.x.toFixed(2)} ${c2.y.toFixed(2)} ${to.x.toFixed(2)} ${to.y.toFixed(2)}`,
      color: props.relationColors[edge.relationType] || props.relationColors.CUSTOM || '#6d756a',
      dashed: edge.relationType === 'DEPENDENCY' || edge.relationType === 'EVIDENCE',
      sourceAngle: assignment.sourceAngle,
      targetAngle: assignment.targetAngle,
      sourceShell: assignment.sourceShell,
      targetShell: assignment.targetShell,
    })
  }
  return result
})

function radialPositions(count: number): Array<{ x: number; y: number }> {
  if (count <= 0) return []
  if (count === 1) return [{ x: 50, y: 50 }]
  if (count === 2) return [{ x: 30, y: 50 }, { x: 70, y: 50 }]
  if (count <= 8) {
    return Array.from({ length: count }, (_, index) => {
      const angle = -Math.PI / 2 + (index * TAU) / count
      return { x: 50 + Math.cos(angle) * 34, y: 50 + Math.sin(angle) * 33 }
    })
  }
  const outerCount = 8
  const innerCount = count - outerCount
  const outer = Array.from({ length: outerCount }, (_, index) => {
    const angle = -Math.PI / 2 + (index * TAU) / outerCount
    return { x: 50 + Math.cos(angle) * 39, y: 50 + Math.sin(angle) * 37 }
  })
  const inner = Array.from({ length: innerCount }, (_, index) => {
    if (innerCount === 1) return { x: 50, y: 50 }
    const angle = -Math.PI / 2 + (index * TAU) / innerCount
    return { x: 50 + Math.cos(angle) * 20, y: 50 + Math.sin(angle) * 19 }
  })
  return [...outer, ...inner]
}

function relationCount(nodeId: string): number {
  return props.edges.filter((edge) => edge.sourceNodeId === nodeId || edge.targetNodeId === nodeId).length
}

function nodeStyle(item: DotNodeLayout) {
  const diameter = props.dotMode ? nodeDiameter.value : nodeRadius.value * 2
  const width = Math.max(measured.width || size.width, 320)
  const height = Math.max(measured.height || size.height, 240)
  return {
    left: `${(item.center.x / width) * 100}%`,
    top: `${(item.center.y / height) * 100}%`,
    width: `${diameter}px`,
    height: `${diameter}px`,
    '--node-accent': props.color,
  }
}

function nodeLabel(item: DotNodeLayout) {
  return `${props.nodeKindLabels[item.node.nodeKind] || item.node.nodeKind} ${item.node.displayName}`
}

function nodeTooltip(item: DotNodeLayout) {
  return `${item.node.displayName} · ${props.statusLabels[item.node.status] || item.node.status} · ${relationCount(item.node.id)} 关联`
}

onMounted(() => {
  resizeObserver = new ResizeObserver((entries) => {
    const rect = entries[0]?.contentRect
    if (!rect) return
    measured.width = rect.width
    measured.height = rect.height
    if (!size.width || Math.abs(size.width - 760) < 1) size.width = rect.width
    if (!size.height || Math.abs(size.height - 320) < 1) size.height = rect.height
  })
  if (root.value) resizeObserver.observe(root.value)
})

onBeforeUnmount(() => {
  resizeObserver?.disconnect()
  resizeObserver = null
})
</script>

<template>
  <div
    ref="root"
    class="topology-circle-canvas topology-circle-graph"
    :class="{ 'is-dot-map': dotMode }"
    :data-group-id="groupId"
    :data-internal-edge-count="internalEdges.length"
  >
    <svg class="topology-circle-links" :viewBox="`0 0 ${canvasWidth} ${canvasHeight}`" aria-hidden="true">
      <g v-for="route in routes" :key="route.edge.id" :data-edge-id="route.edge.id" :data-source-node-id="route.edge.sourceNodeId" :data-target-node-id="route.edge.targetNodeId">
        <path
          :d="route.path"
          :style="{ stroke: route.color }"
          :class="{ dashed: route.dashed, selected: route.edge.id === props.selectedEdgeId }"
          :data-source-angle="route.sourceAngle.toFixed(6)"
          :data-target-angle="route.targetAngle.toFixed(6)"
          :data-source-shell="route.sourceShell"
          :data-target-shell="route.targetShell"
        />
        <circle :cx="route.from.x" :cy="route.from.y" r="2.1" :style="{ fill: route.color }" />
        <circle :cx="route.to.x" :cy="route.to.y" r="2.1" :style="{ fill: route.color }" />
        <title>{{ relationLabels[route.edge.relationType] || route.edge.relationType }}{{ route.edge.remark ? ` · ${route.edge.remark}` : '' }}</title>
      </g>
    </svg>

    <button
      v-for="item in nodeLayouts"
      :key="item.node.id"
      type="button"
      class="topology-node topology-circle-node"
      :class="{
        selected: item.node.id === selectedNodeId,
        compact,
        'topology-dot-node': dotMode,
        'related-node': props.relatedNodeIds?.has(item.node.id),
      }"
      :style="nodeStyle(item)"
      :data-node-id="item.node.id"
      :data-group-id="groupId"
      :data-relation-count="relationCount(item.node.id)"
      :aria-label="nodeLabel(item)"
      :title="nodeTooltip(item)"
      @click="emit('select', item.node)"
    >
      <template v-if="dotMode">
        <i class="topology-dot" :class="item.node.status" />
        <span class="topology-dot-label">{{ item.node.displayName }}</span>
        <span v-if="relationCount(item.node.id) > 1" class="topology-dot-count">{{ relationCount(item.node.id) }}</span>
      </template>
      <template v-else>
        <i class="topology-dot" :class="item.node.status" />
        <span class="topology-circle-kind">{{ nodeKindLabels[item.node.nodeKind] || item.node.nodeKind }}</span>
        <b>{{ item.node.displayName }}</b>
        <small>{{ statusLabels[item.node.status] || item.node.status }} · {{ relationCount(item.node.id) }} 关联</small>
        <span v-if="item.node.previewMode !== 'NONE'" class="topology-circle-preview">
          {{ previewModeLabels[item.node.previewMode] || item.node.previewMode }}
        </span>
      </template>
    </button>
  </div>
</template>
