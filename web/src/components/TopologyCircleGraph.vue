<script setup lang="ts">
import { computed, onBeforeUnmount, onMounted, reactive, ref } from 'vue'
import type { TopologyEdge, TopologyNode } from '../api/types'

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
}>()

const emit = defineEmits<{ select: [node: TopologyNode] }>()

interface Point { x: number; y: number }
interface CircleNodeLayout { node: TopologyNode; center: Point; radius: number }
interface PeerGroup { peerId: string; desiredAngle: number; edges: TopologyEdge[] }
interface CircleRoute {
  edge: TopologyEdge
  path: string
  from: Point
  to: Point
  color: string
  dashed: boolean
}

const root = ref<HTMLDivElement | null>(null)
const size = reactive({ width: 760, height: 360 })
let resizeObserver: ResizeObserver | null = null
const TAU = Math.PI * 2
const BUNDLE_STEP = Math.PI / 72
const CONTROL_FACTOR = 0.34

const compact = computed(() => props.nodes.length > 6)
const nodeRadius = computed(() => compact.value ? 44 : 56)
const nodeDiameter = computed(() => nodeRadius.value * 2)

const nodeLayouts = computed<CircleNodeLayout[]>(() => {
  const positions = radialPositions(props.nodes.length)
  const width = Math.max(size.width, 320)
  const height = Math.max(size.height, 300)
  return props.nodes.map((node, index) => ({
    node,
    center: {
      x: (positions[index]?.x ?? 50) / 100 * width,
      y: (positions[index]?.y ?? 50) / 100 * height,
    },
    radius: nodeRadius.value,
  }))
})

const nodeMap = computed(() => new Map(nodeLayouts.value.map((item) => [item.node.id, item])))

const internalEdges = computed(() => {
  const ids = new Set(props.nodes.map((node) => node.id))
  return props.edges.filter((edge) => ids.has(edge.sourceNodeId) && ids.has(edge.targetNodeId))
})

const routes = computed<CircleRoute[]>(() => {
  const pairGroups = new Map<string, TopologyEdge[]>()
  for (const edge of internalEdges.value) {
    const key = pairKey(edge.sourceNodeId, edge.targetNodeId)
    const list = pairGroups.get(key) || []
    list.push(edge)
    pairGroups.set(key, list)
  }

  const peerBaseAngles = new Map<string, Map<string, number>>()
  for (const item of nodeLayouts.value) {
    const peers = new Map<string, TopologyEdge[]>()
    for (const edge of internalEdges.value) {
      const peerId = edge.sourceNodeId === item.node.id ? edge.targetNodeId
        : edge.targetNodeId === item.node.id ? edge.sourceNodeId : ''
      if (!peerId) continue
      const list = peers.get(peerId) || []
      list.push(edge)
      peers.set(peerId, list)
    }
    const peerGroups: PeerGroup[] = []
    for (const [peerId, peerEdges] of peers) {
      const peer = nodeMap.value.get(peerId)
      if (!peer) continue
      peerGroups.push({
        peerId,
        desiredAngle: Math.atan2(peer.center.y - item.center.y, peer.center.x - item.center.x),
        edges: peerEdges,
      })
    }
    peerBaseAngles.set(item.node.id, distributePeerAngles(peerGroups))
  }

  const result: CircleRoute[] = []
  for (const edgeGroup of pairGroups.values()) {
    const first = edgeGroup[0]
    const source = nodeMap.value.get(first.sourceNodeId)
    const target = nodeMap.value.get(first.targetNodeId)
    if (!source || !target) continue
    const sourceBase = peerBaseAngles.get(source.node.id)?.get(target.node.id) ?? Math.atan2(target.center.y - source.center.y, target.center.x - source.center.x)
    const targetBase = peerBaseAngles.get(target.node.id)?.get(source.node.id) ?? Math.atan2(source.center.y - target.center.y, source.center.x - target.center.x)
    edgeGroup.forEach((edge, index) => {
      const offset = (index - (edgeGroup.length - 1) / 2) * BUNDLE_STEP
      const sourceAngle = sourceBase + offset
      const targetAngle = targetBase - offset
      const from = portPoint(source, sourceAngle)
      const to = portPoint(target, targetAngle)
      const control = Math.min(Math.hypot(to.x - from.x, to.y - from.y) * CONTROL_FACTOR, 112)
      const c1 = {
        x: from.x + Math.cos(sourceAngle) * control,
        y: from.y + Math.sin(sourceAngle) * control,
      }
      const c2 = {
        x: to.x + Math.cos(targetAngle) * control,
        y: to.y + Math.sin(targetAngle) * control,
      }
      result.push({
        edge,
        from,
        to,
        path: `M ${from.x} ${from.y} C ${c1.x} ${c1.y} ${c2.x} ${c2.y} ${to.x} ${to.y}`,
        color: props.relationColors[edge.relationType] || props.relationColors.CUSTOM || '#6d756a',
        dashed: edge.relationType === 'DEPENDENCY' || edge.relationType === 'EVIDENCE',
      })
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
      return { x: 50 + Math.cos(angle) * 35, y: 50 + Math.sin(angle) * 34 }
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

function distributePeerAngles(peerGroups: PeerGroup[]): Map<string, number> {
  const result = new Map<string, number>()
  if (!peerGroups.length) return result
  const sorted = peerGroups
    .map((group) => ({ ...group, desiredAngle: normalizeAngle(group.desiredAngle) }))
    .sort((a, b) => a.desiredAngle - b.desiredAngle)
  if (sorted.length === 1) {
    result.set(sorted[0].peerId, sorted[0].desiredAngle)
    return result
  }

  let largestGap = -1
  let gapStart = 0
  for (let index = 0; index < sorted.length; index += 1) {
    const current = sorted[index].desiredAngle
    const next = index === sorted.length - 1
      ? sorted[0].desiredAngle + TAU
      : sorted[index + 1].desiredAngle
    const gap = next - current
    if (gap > largestGap) {
      largestGap = gap
      gapStart = index
    }
  }
  const span = TAU - largestGap
  const center = normalizeAngle(sorted[gapStart].desiredAngle + largestGap + span / 2)

  if (sorted.length >= 4 || span >= Math.PI * 1.2) {
    // Many peers: use a full-circle uniform distribution. This directly
    // controls per-node fan-in/fan-out instead of clustering all ports toward
    // geometric directions.
    const spacing = TAU / sorted.length
    let bestBase = 0
    let bestCost = Number.POSITIVE_INFINITY
    for (const candidate of sorted) {
      const base = candidate.desiredAngle
      let cost = 0
      for (let index = 0; index < sorted.length; index += 1) {
        cost += circularDistance(base + index * spacing, sorted[index].desiredAngle)
      }
      if (cost < bestCost) {
        bestCost = cost
        bestBase = base
      }
    }
    sorted.forEach((group, index) => result.set(group.peerId, normalizeAngle(bestBase + index * spacing)))
    return result
  }

  // Few peers on one side: spread them over the occupied arc with a marked
  // gap opposite that side, so cables do not cross the node or merge at one
  // point. The arc stays centered on the actual peer direction.
  const occupiedArc = Math.max(span, (sorted.length - 1) * Math.PI / 7)
  const arc = Math.min(occupiedArc, TAU - Math.PI / 4)
  const spacing = arc / Math.max(1, sorted.length - 1)
  const start = center - arc / 2
  sorted.forEach((group, index) => result.set(group.peerId, normalizeAngle(start + index * spacing)))
  return result
}

function portPoint(item: CircleNodeLayout, angle: number): Point {
  return {
    x: item.center.x + Math.cos(angle) * (item.radius + 1),
    y: item.center.y + Math.sin(angle) * (item.radius + 1),
  }
}

function pairKey(left: string, right: string): string {
  return left < right ? `${left}|${right}` : `${right}|${left}`
}

function normalizeAngle(angle: number): number {
  const normalized = angle % TAU
  return normalized < 0 ? normalized + TAU : normalized
}

function circularDistance(left: number, right: number): number {
  const difference = Math.abs(normalizeAngle(left) - normalizeAngle(right))
  return Math.min(difference, TAU - difference)
}

function relationCount(nodeId: string): number {
  return props.edges.filter((edge) => edge.sourceNodeId === nodeId || edge.targetNodeId === nodeId).length
}

function nodeStyle(item: CircleNodeLayout) {
  return {
    left: `${item.center.x}px`,
    top: `${item.center.y}px`,
    width: `${nodeDiameter.value}px`,
    height: `${nodeDiameter.value}px`,
    '--node-accent': props.color,
  }
}

onMounted(() => {
  resizeObserver = new ResizeObserver((entries) => {
    const rect = entries[0]?.contentRect
    if (!rect) return
    size.width = rect.width
    size.height = rect.height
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
    :data-group-id="groupId"
    :data-internal-edge-count="internalEdges.length"
  >
    <svg class="topology-circle-links" :viewBox="`0 0 ${size.width} ${size.height}`" aria-hidden="true">
      <g v-for="route in routes" :key="route.edge.id">
        <path :d="route.path" :style="{ stroke: route.color }" :class="{ dashed: route.dashed }" />
        <circle :cx="route.from.x" :cy="route.from.y" r="2.2" :style="{ fill: route.color }" />
        <circle :cx="route.to.x" :cy="route.to.y" r="2.2" :style="{ fill: route.color }" />
        <title>{{ relationLabels[route.edge.relationType] || route.edge.relationType }}{{ route.edge.remark ? ` · ${route.edge.remark}` : '' }}</title>
      </g>
    </svg>

    <button
      v-for="item in nodeLayouts"
      :key="item.node.id"
      type="button"
      class="topology-node topology-circle-node"
      :class="{ selected: item.node.id === selectedNodeId, compact }"
      :style="nodeStyle(item)"
      :data-node-id="item.node.id"
      :data-group-id="groupId"
      :aria-label="`${nodeKindLabels[item.node.nodeKind] || item.node.nodeKind} ${item.node.displayName}`"
      :title="item.node.displayName"
      @click="emit('select', item.node)"
    >
      <i class="topology-dot" :class="item.node.status" />
      <span class="topology-circle-kind">{{ nodeKindLabels[item.node.nodeKind] || item.node.nodeKind }}</span>
      <b>{{ item.node.displayName }}</b>
      <small>{{ statusLabels[item.node.status] || item.node.status }} · {{ relationCount(item.node.id) }} 项关联</small>
      <span v-if="item.node.previewMode !== 'NONE'" class="topology-circle-preview">
        {{ previewModeLabels[item.node.previewMode] || item.node.previewMode }}
      </span>
    </button>
  </div>
</template>
