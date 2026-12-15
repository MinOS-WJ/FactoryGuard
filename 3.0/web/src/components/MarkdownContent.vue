<script setup lang="ts">
import { computed } from 'vue'
import MarkdownIt from 'markdown-it'

const props = defineProps<{ content: string }>()
const markdown = new MarkdownIt({
  html: false,
  linkify: true,
  breaks: true,
  typographer: false,
})

const defaultValidateLink = markdown.validateLink.bind(markdown)
markdown.validateLink = (url: string) => /^(https?:\/\/|mailto:|tel:|#|\/(?!\/))/i.test(url) && defaultValidateLink(url)

const defaultLinkOpen = markdown.renderer.rules.link_open
markdown.renderer.rules.link_open = (tokens, index, options, env, self) => {
  const href = tokens[index].attrGet('href') || ''
  if (/^https?:\/\//i.test(href)) {
    tokens[index].attrSet('target', '_blank')
    tokens[index].attrSet('rel', 'noopener noreferrer nofollow')
  }
  return defaultLinkOpen ? defaultLinkOpen(tokens, index, options, env, self) : self.renderToken(tokens, index, options)
}

function escapeHtml(value: string): string {
  return value.replace(/[&<>"']/g, (character) => ({
    '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;',
  })[character] || character)
}

const html = computed(() => {
  try {
    return markdown.render(props.content || '')
  } catch {
    return `<p>${escapeHtml(props.content || '')}</p>`
  }
})
</script>

<template>
  <div class="markdown-body" v-html="html" />
</template>
