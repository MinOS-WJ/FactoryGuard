import { computed, onMounted, ref } from 'vue';
import { useRoute, useRouter } from 'vue-router';
import { ElMessage, ElMessageBox } from 'element-plus';
import { Download, RefreshLeft, Select, UserFilled } from '@element-plus/icons-vue';
import { api, errorMessage } from '../api/client';
import { useAuthStore } from '../stores/auth';
const auth = useAuthStore();
const route = useRoute();
const router = useRouter();
const incident = ref(null);
const loading = ref(true);
const acting = ref(false);
const evidence = computed(() => incident.value?.evidence?.[0]);
const canDownload = computed(() => Boolean(evidence.value?.status === 'READY' && auth.can('evidence.view') && auth.can('evidence.export')));
function severityLabel(value) {
    return { high: '高危', critical: '紧急', medium: '关注', low: '提示' }[value] || value;
}
function statusLabel(value) {
    return { OPEN: '待受理', ACKNOWLEDGED: '已确认', ASSIGNED: '已指派', PROCESSING: '处置中', RESOLVED: '已解决待复核', FALSE_POSITIVE: '误报待确认', CLOSED: '已关闭', REOPENED: '已重开' }[value] || value;
}
function evidenceStatusLabel(value) {
    return { QUEUED: '等待媒体处理', RUNNING: '正在生成证据', FAILED: '证据生成失败', EXPIRED: '证据已过期' }[value] || value;
}
async function load() {
    loading.value = true;
    try {
        incident.value = await api(`/api/incidents/${route.params.id}`);
    }
    catch (error) {
        ElMessage.error(errorMessage(error));
    }
    finally {
        loading.value = false;
    }
}
async function act(action) {
    let result = '';
    let note = '';
    if (action === 'resolve') {
        const response = await ElMessageBox.prompt('请输入处置结果', '提交处置', { inputType: 'textarea', inputValidator: (value) => Boolean(value?.trim()) || '处置结果不能为空' });
        result = response.value;
    }
    else if (action === 'reopen' || action === 'close') {
        const response = await ElMessageBox.prompt('请填写说明', '确认操作');
        note = response.value;
    }
    acting.value = true;
    try {
        await api(`/api/incidents/${route.params.id}/actions`, { method: 'post', data: { action, note, result, expectedVersion: incident.value?.version } });
        ElMessage.success('险情状态已更新');
        await load();
    }
    catch (error) {
        ElMessage.error(errorMessage(error));
    }
    finally {
        acting.value = false;
    }
}
function downloadEvidence() {
    if (!incident.value || !evidence.value)
        return;
    window.open(`/api/incidents/${incident.value.id}/evidence/${evidence.value.id}/download`, '_blank');
}
onMounted(load);
const __VLS_ctx = {
    ...{},
    ...{},
};
let __VLS_components;
let __VLS_intrinsics;
let __VLS_directives;
__VLS_asFunctionalElement1(__VLS_intrinsics.div, __VLS_intrinsics.div)({
    ...{ class: "page-stack" },
});
__VLS_asFunctionalDirective(__VLS_directives.vLoading, {})(null, { ...__VLS_directiveBindingRestFields, value: (__VLS_ctx.loading) }, null, null);
/** @type {__VLS_StyleScopedClasses['page-stack']} */ ;
__VLS_asFunctionalElement1(__VLS_intrinsics.button, __VLS_intrinsics.button)({
    ...{ onClick: (...[$event]) => {
            __VLS_ctx.router.back();
            // @ts-ignore
            [vLoading, loading, router,];
        } },
    ...{ class: "back-link" },
});
/** @type {__VLS_StyleScopedClasses['back-link']} */ ;
let __VLS_0;
/** @ts-ignore @type {typeof __VLS_components.elIcon | typeof __VLS_components.ElIcon | typeof __VLS_components.elIcon | typeof __VLS_components.ElIcon} */
elIcon;
// @ts-ignore
const __VLS_1 = __VLS_asFunctionalComponent1(__VLS_0, new __VLS_0({}));
const __VLS_2 = __VLS_1({}, ...__VLS_functionalComponentArgsRest(__VLS_1));
const { default: __VLS_5 } = __VLS_3.slots;
let __VLS_6;
/** @ts-ignore @type {typeof __VLS_components.RefreshLeft} */
RefreshLeft;
// @ts-ignore
const __VLS_7 = __VLS_asFunctionalComponent1(__VLS_6, new __VLS_6({}));
const __VLS_8 = __VLS_7({}, ...__VLS_functionalComponentArgsRest(__VLS_7));
// @ts-ignore
[];
var __VLS_3;
if (__VLS_ctx.incident) {
    __VLS_asFunctionalElement1(__VLS_intrinsics.section, __VLS_intrinsics.section)({
        ...{ class: "incident-hero" },
    });
    /** @type {__VLS_StyleScopedClasses['incident-hero']} */ ;
    __VLS_asFunctionalElement1(__VLS_intrinsics.div, __VLS_intrinsics.div)({});
    __VLS_asFunctionalElement1(__VLS_intrinsics.div, __VLS_intrinsics.div)({
        ...{ class: "eyebrow" },
    });
    /** @type {__VLS_StyleScopedClasses['eyebrow']} */ ;
    (__VLS_ctx.incident.incidentNo);
    __VLS_asFunctionalElement1(__VLS_intrinsics.h2, __VLS_intrinsics.h2)({});
    (__VLS_ctx.incident.title);
    __VLS_asFunctionalElement1(__VLS_intrinsics.p, __VLS_intrinsics.p)({});
    (__VLS_ctx.incident.siteName);
    (__VLS_ctx.incident.channelName);
    (new Date(__VLS_ctx.incident.occurredAt).toLocaleString());
    __VLS_asFunctionalElement1(__VLS_intrinsics.div, __VLS_intrinsics.div)({
        ...{ class: "incident-tags" },
    });
    /** @type {__VLS_StyleScopedClasses['incident-tags']} */ ;
    let __VLS_11;
    /** @ts-ignore @type {typeof __VLS_components.elTag | typeof __VLS_components.ElTag | typeof __VLS_components.elTag | typeof __VLS_components.ElTag} */
    elTag;
    // @ts-ignore
    const __VLS_12 = __VLS_asFunctionalComponent1(__VLS_11, new __VLS_11({
        effect: "dark",
        type: (['high', 'critical'].includes(__VLS_ctx.incident.severity) ? 'danger' : 'warning'),
    }));
    const __VLS_13 = __VLS_12({
        effect: "dark",
        type: (['high', 'critical'].includes(__VLS_ctx.incident.severity) ? 'danger' : 'warning'),
    }, ...__VLS_functionalComponentArgsRest(__VLS_12));
    const { default: __VLS_16 } = __VLS_14.slots;
    (__VLS_ctx.severityLabel(__VLS_ctx.incident.severity));
    // @ts-ignore
    [incident, incident, incident, incident, incident, incident, incident, incident, severityLabel,];
    var __VLS_14;
    let __VLS_17;
    /** @ts-ignore @type {typeof __VLS_components.elTag | typeof __VLS_components.ElTag | typeof __VLS_components.elTag | typeof __VLS_components.ElTag} */
    elTag;
    // @ts-ignore
    const __VLS_18 = __VLS_asFunctionalComponent1(__VLS_17, new __VLS_17({
        effect: "plain",
    }));
    const __VLS_19 = __VLS_18({
        effect: "plain",
    }, ...__VLS_functionalComponentArgsRest(__VLS_18));
    const { default: __VLS_22 } = __VLS_20.slots;
    (__VLS_ctx.statusLabel(__VLS_ctx.incident.status));
    // @ts-ignore
    [incident, statusLabel,];
    var __VLS_20;
    __VLS_asFunctionalElement1(__VLS_intrinsics.section, __VLS_intrinsics.section)({
        ...{ class: "split-grid detail-grid" },
    });
    /** @type {__VLS_StyleScopedClasses['split-grid']} */ ;
    /** @type {__VLS_StyleScopedClasses['detail-grid']} */ ;
    __VLS_asFunctionalElement1(__VLS_intrinsics.article, __VLS_intrinsics.article)({
        ...{ class: "panel" },
    });
    /** @type {__VLS_StyleScopedClasses['panel']} */ ;
    __VLS_asFunctionalElement1(__VLS_intrinsics.div, __VLS_intrinsics.div)({
        ...{ class: "panel-head" },
    });
    /** @type {__VLS_StyleScopedClasses['panel-head']} */ ;
    __VLS_asFunctionalElement1(__VLS_intrinsics.div, __VLS_intrinsics.div)({});
    __VLS_asFunctionalElement1(__VLS_intrinsics.span, __VLS_intrinsics.span)({});
    __VLS_asFunctionalElement1(__VLS_intrinsics.small, __VLS_intrinsics.small)({});
    __VLS_asFunctionalElement1(__VLS_intrinsics.div, __VLS_intrinsics.div)({
        ...{ class: "action-stack" },
    });
    /** @type {__VLS_StyleScopedClasses['action-stack']} */ ;
    if (['OPEN', 'REOPENED'].includes(__VLS_ctx.incident.status) && __VLS_ctx.auth.can('incident.handle')) {
        let __VLS_23;
        /** @ts-ignore @type {typeof __VLS_components.elButton | typeof __VLS_components.ElButton | typeof __VLS_components.elButton | typeof __VLS_components.ElButton} */
        elButton;
        // @ts-ignore
        const __VLS_24 = __VLS_asFunctionalComponent1(__VLS_23, new __VLS_23({
            ...{ 'onClick': {} },
            type: "primary",
            icon: (__VLS_ctx.Select),
            loading: (__VLS_ctx.acting),
        }));
        const __VLS_25 = __VLS_24({
            ...{ 'onClick': {} },
            type: "primary",
            icon: (__VLS_ctx.Select),
            loading: (__VLS_ctx.acting),
        }, ...__VLS_functionalComponentArgsRest(__VLS_24));
        let __VLS_28;
        const __VLS_29 = ({ click: {} },
            { onClick: (...[$event]) => {
                    if (!(__VLS_ctx.incident))
                        return;
                    if (!(['OPEN', 'REOPENED'].includes(__VLS_ctx.incident.status) && __VLS_ctx.auth.can('incident.handle')))
                        return;
                    __VLS_ctx.act('acknowledge');
                    // @ts-ignore
                    [incident, auth, Select, acting, act,];
                } });
        const { default: __VLS_30 } = __VLS_26.slots;
        // @ts-ignore
        [];
        var __VLS_26;
        var __VLS_27;
    }
    if (['OPEN', 'ACKNOWLEDGED', 'REOPENED'].includes(__VLS_ctx.incident.status) && __VLS_ctx.auth.can('incident.assign')) {
        let __VLS_31;
        /** @ts-ignore @type {typeof __VLS_components.elButton | typeof __VLS_components.ElButton | typeof __VLS_components.elButton | typeof __VLS_components.ElButton} */
        elButton;
        // @ts-ignore
        const __VLS_32 = __VLS_asFunctionalComponent1(__VLS_31, new __VLS_31({
            ...{ 'onClick': {} },
            icon: (__VLS_ctx.UserFilled),
        }));
        const __VLS_33 = __VLS_32({
            ...{ 'onClick': {} },
            icon: (__VLS_ctx.UserFilled),
        }, ...__VLS_functionalComponentArgsRest(__VLS_32));
        let __VLS_36;
        const __VLS_37 = ({ click: {} },
            { onClick: (...[$event]) => {
                    if (!(__VLS_ctx.incident))
                        return;
                    if (!(['OPEN', 'ACKNOWLEDGED', 'REOPENED'].includes(__VLS_ctx.incident.status) && __VLS_ctx.auth.can('incident.assign')))
                        return;
                    __VLS_ctx.act('assign');
                    // @ts-ignore
                    [incident, auth, act, UserFilled,];
                } });
        const { default: __VLS_38 } = __VLS_34.slots;
        // @ts-ignore
        [];
        var __VLS_34;
        var __VLS_35;
    }
    if (['ACKNOWLEDGED', 'ASSIGNED', 'REOPENED'].includes(__VLS_ctx.incident.status) && __VLS_ctx.auth.can('incident.handle')) {
        let __VLS_39;
        /** @ts-ignore @type {typeof __VLS_components.elButton | typeof __VLS_components.ElButton | typeof __VLS_components.elButton | typeof __VLS_components.ElButton} */
        elButton;
        // @ts-ignore
        const __VLS_40 = __VLS_asFunctionalComponent1(__VLS_39, new __VLS_39({
            ...{ 'onClick': {} },
            type: "primary",
            plain: true,
            loading: (__VLS_ctx.acting),
        }));
        const __VLS_41 = __VLS_40({
            ...{ 'onClick': {} },
            type: "primary",
            plain: true,
            loading: (__VLS_ctx.acting),
        }, ...__VLS_functionalComponentArgsRest(__VLS_40));
        let __VLS_44;
        const __VLS_45 = ({ click: {} },
            { onClick: (...[$event]) => {
                    if (!(__VLS_ctx.incident))
                        return;
                    if (!(['ACKNOWLEDGED', 'ASSIGNED', 'REOPENED'].includes(__VLS_ctx.incident.status) && __VLS_ctx.auth.can('incident.handle')))
                        return;
                    __VLS_ctx.act('start');
                    // @ts-ignore
                    [incident, auth, acting, act,];
                } });
        const { default: __VLS_46 } = __VLS_42.slots;
        // @ts-ignore
        [];
        var __VLS_42;
        var __VLS_43;
    }
    if (__VLS_ctx.incident.status === 'PROCESSING' && __VLS_ctx.auth.can('incident.handle')) {
        let __VLS_47;
        /** @ts-ignore @type {typeof __VLS_components.elButton | typeof __VLS_components.ElButton | typeof __VLS_components.elButton | typeof __VLS_components.ElButton} */
        elButton;
        // @ts-ignore
        const __VLS_48 = __VLS_asFunctionalComponent1(__VLS_47, new __VLS_47({
            ...{ 'onClick': {} },
            type: "success",
            loading: (__VLS_ctx.acting),
        }));
        const __VLS_49 = __VLS_48({
            ...{ 'onClick': {} },
            type: "success",
            loading: (__VLS_ctx.acting),
        }, ...__VLS_functionalComponentArgsRest(__VLS_48));
        let __VLS_52;
        const __VLS_53 = ({ click: {} },
            { onClick: (...[$event]) => {
                    if (!(__VLS_ctx.incident))
                        return;
                    if (!(__VLS_ctx.incident.status === 'PROCESSING' && __VLS_ctx.auth.can('incident.handle')))
                        return;
                    __VLS_ctx.act('resolve');
                    // @ts-ignore
                    [incident, auth, acting, act,];
                } });
        const { default: __VLS_54 } = __VLS_50.slots;
        // @ts-ignore
        [];
        var __VLS_50;
        var __VLS_51;
    }
    if (__VLS_ctx.incident.status === 'RESOLVED' && __VLS_ctx.auth.can('incident.close')) {
        let __VLS_55;
        /** @ts-ignore @type {typeof __VLS_components.elButton | typeof __VLS_components.ElButton | typeof __VLS_components.elButton | typeof __VLS_components.ElButton} */
        elButton;
        // @ts-ignore
        const __VLS_56 = __VLS_asFunctionalComponent1(__VLS_55, new __VLS_55({
            ...{ 'onClick': {} },
            type: "success",
            loading: (__VLS_ctx.acting),
        }));
        const __VLS_57 = __VLS_56({
            ...{ 'onClick': {} },
            type: "success",
            loading: (__VLS_ctx.acting),
        }, ...__VLS_functionalComponentArgsRest(__VLS_56));
        let __VLS_60;
        const __VLS_61 = ({ click: {} },
            { onClick: (...[$event]) => {
                    if (!(__VLS_ctx.incident))
                        return;
                    if (!(__VLS_ctx.incident.status === 'RESOLVED' && __VLS_ctx.auth.can('incident.close')))
                        return;
                    __VLS_ctx.act('close');
                    // @ts-ignore
                    [incident, auth, acting, act,];
                } });
        const { default: __VLS_62 } = __VLS_58.slots;
        // @ts-ignore
        [];
        var __VLS_58;
        var __VLS_59;
    }
    if (['CLOSED', 'FALSE_POSITIVE'].includes(__VLS_ctx.incident.status) && __VLS_ctx.auth.can('incident.reopen')) {
        let __VLS_63;
        /** @ts-ignore @type {typeof __VLS_components.elButton | typeof __VLS_components.ElButton | typeof __VLS_components.elButton | typeof __VLS_components.ElButton} */
        elButton;
        // @ts-ignore
        const __VLS_64 = __VLS_asFunctionalComponent1(__VLS_63, new __VLS_63({
            ...{ 'onClick': {} },
            type: "warning",
            loading: (__VLS_ctx.acting),
        }));
        const __VLS_65 = __VLS_64({
            ...{ 'onClick': {} },
            type: "warning",
            loading: (__VLS_ctx.acting),
        }, ...__VLS_functionalComponentArgsRest(__VLS_64));
        let __VLS_68;
        const __VLS_69 = ({ click: {} },
            { onClick: (...[$event]) => {
                    if (!(__VLS_ctx.incident))
                        return;
                    if (!(['CLOSED', 'FALSE_POSITIVE'].includes(__VLS_ctx.incident.status) && __VLS_ctx.auth.can('incident.reopen')))
                        return;
                    __VLS_ctx.act('reopen');
                    // @ts-ignore
                    [incident, auth, acting, act,];
                } });
        const { default: __VLS_70 } = __VLS_66.slots;
        // @ts-ignore
        [];
        var __VLS_66;
        var __VLS_67;
    }
    if (!__VLS_ctx.auth.can('incident.handle') && !__VLS_ctx.auth.can('incident.assign')) {
        __VLS_asFunctionalElement1(__VLS_intrinsics.div, __VLS_intrinsics.div)({
            ...{ class: "empty-state compact" },
        });
        /** @type {__VLS_StyleScopedClasses['empty-state']} */ ;
        /** @type {__VLS_StyleScopedClasses['compact']} */ ;
    }
    __VLS_asFunctionalElement1(__VLS_intrinsics.article, __VLS_intrinsics.article)({
        ...{ class: "panel" },
    });
    /** @type {__VLS_StyleScopedClasses['panel']} */ ;
    __VLS_asFunctionalElement1(__VLS_intrinsics.div, __VLS_intrinsics.div)({
        ...{ class: "panel-head" },
    });
    /** @type {__VLS_StyleScopedClasses['panel-head']} */ ;
    __VLS_asFunctionalElement1(__VLS_intrinsics.div, __VLS_intrinsics.div)({});
    __VLS_asFunctionalElement1(__VLS_intrinsics.span, __VLS_intrinsics.span)({});
    __VLS_asFunctionalElement1(__VLS_intrinsics.small, __VLS_intrinsics.small)({});
    if (__VLS_ctx.evidence) {
        __VLS_asFunctionalElement1(__VLS_intrinsics.div, __VLS_intrinsics.div)({
            ...{ class: "evidence-state" },
        });
        /** @type {__VLS_StyleScopedClasses['evidence-state']} */ ;
        __VLS_asFunctionalElement1(__VLS_intrinsics.div, __VLS_intrinsics.div)({
            ...{ class: "evidence-icon" },
        });
        /** @type {__VLS_StyleScopedClasses['evidence-icon']} */ ;
        let __VLS_71;
        /** @ts-ignore @type {typeof __VLS_components.elIcon | typeof __VLS_components.ElIcon | typeof __VLS_components.elIcon | typeof __VLS_components.ElIcon} */
        elIcon;
        // @ts-ignore
        const __VLS_72 = __VLS_asFunctionalComponent1(__VLS_71, new __VLS_71({}));
        const __VLS_73 = __VLS_72({}, ...__VLS_functionalComponentArgsRest(__VLS_72));
        const { default: __VLS_76 } = __VLS_74.slots;
        let __VLS_77;
        /** @ts-ignore @type {typeof __VLS_components.Download} */
        Download;
        // @ts-ignore
        const __VLS_78 = __VLS_asFunctionalComponent1(__VLS_77, new __VLS_77({}));
        const __VLS_79 = __VLS_78({}, ...__VLS_functionalComponentArgsRest(__VLS_78));
        // @ts-ignore
        [auth, auth, evidence,];
        var __VLS_74;
        __VLS_asFunctionalElement1(__VLS_intrinsics.div, __VLS_intrinsics.div)({});
        __VLS_asFunctionalElement1(__VLS_intrinsics.b, __VLS_intrinsics.b)({});
        (__VLS_ctx.evidence.status === 'READY' ? 'MP4 证据可下载' : __VLS_ctx.evidenceStatusLabel(__VLS_ctx.evidence.status));
        __VLS_asFunctionalElement1(__VLS_intrinsics.small, __VLS_intrinsics.small)({});
        (__VLS_ctx.evidence.fileSize ? `${(__VLS_ctx.evidence.fileSize / 1024 / 1024).toFixed(2)} MB` : '等待媒体处理');
        __VLS_asFunctionalElement1(__VLS_intrinsics.div, __VLS_intrinsics.div)({
            ...{ class: "meta-line" },
        });
        /** @type {__VLS_StyleScopedClasses['meta-line']} */ ;
        __VLS_asFunctionalElement1(__VLS_intrinsics.span, __VLS_intrinsics.span)({});
        __VLS_asFunctionalElement1(__VLS_intrinsics.b, __VLS_intrinsics.b)({});
        (Math.round(__VLS_ctx.evidence.coverageRatio * 100));
        __VLS_asFunctionalElement1(__VLS_intrinsics.div, __VLS_intrinsics.div)({
            ...{ class: "meta-line" },
        });
        /** @type {__VLS_StyleScopedClasses['meta-line']} */ ;
        __VLS_asFunctionalElement1(__VLS_intrinsics.span, __VLS_intrinsics.span)({});
        __VLS_asFunctionalElement1(__VLS_intrinsics.b, __VLS_intrinsics.b)({});
        ((__VLS_ctx.evidence.durationMs / 1000).toFixed(1));
        if (__VLS_ctx.evidence.sha256) {
            __VLS_asFunctionalElement1(__VLS_intrinsics.div, __VLS_intrinsics.div)({
                ...{ class: "hash-block" },
            });
            /** @type {__VLS_StyleScopedClasses['hash-block']} */ ;
            __VLS_asFunctionalElement1(__VLS_intrinsics.span, __VLS_intrinsics.span)({});
            __VLS_asFunctionalElement1(__VLS_intrinsics.code, __VLS_intrinsics.code)({});
            (__VLS_ctx.evidence.sha256);
        }
        let __VLS_82;
        /** @ts-ignore @type {typeof __VLS_components.elButton | typeof __VLS_components.ElButton | typeof __VLS_components.elButton | typeof __VLS_components.ElButton} */
        elButton;
        // @ts-ignore
        const __VLS_83 = __VLS_asFunctionalComponent1(__VLS_82, new __VLS_82({
            ...{ 'onClick': {} },
            type: "primary",
            disabled: (!__VLS_ctx.canDownload),
        }));
        const __VLS_84 = __VLS_83({
            ...{ 'onClick': {} },
            type: "primary",
            disabled: (!__VLS_ctx.canDownload),
        }, ...__VLS_functionalComponentArgsRest(__VLS_83));
        let __VLS_87;
        const __VLS_88 = ({ click: {} },
            { onClick: (__VLS_ctx.downloadEvidence) });
        const { default: __VLS_89 } = __VLS_85.slots;
        // @ts-ignore
        [evidence, evidence, evidence, evidence, evidence, evidence, evidence, evidence, evidenceStatusLabel, canDownload, downloadEvidence,];
        var __VLS_85;
        var __VLS_86;
        if (__VLS_ctx.evidence.status === 'FAILED') {
            __VLS_asFunctionalElement1(__VLS_intrinsics.small, __VLS_intrinsics.small)({
                ...{ class: "danger-text" },
            });
            /** @type {__VLS_StyleScopedClasses['danger-text']} */ ;
        }
    }
    else {
        __VLS_asFunctionalElement1(__VLS_intrinsics.div, __VLS_intrinsics.div)({
            ...{ class: "empty-state" },
        });
        /** @type {__VLS_StyleScopedClasses['empty-state']} */ ;
    }
    __VLS_asFunctionalElement1(__VLS_intrinsics.section, __VLS_intrinsics.section)({
        ...{ class: "panel" },
    });
    /** @type {__VLS_StyleScopedClasses['panel']} */ ;
    __VLS_asFunctionalElement1(__VLS_intrinsics.div, __VLS_intrinsics.div)({
        ...{ class: "panel-head" },
    });
    /** @type {__VLS_StyleScopedClasses['panel-head']} */ ;
    __VLS_asFunctionalElement1(__VLS_intrinsics.div, __VLS_intrinsics.div)({});
    __VLS_asFunctionalElement1(__VLS_intrinsics.span, __VLS_intrinsics.span)({});
    __VLS_asFunctionalElement1(__VLS_intrinsics.small, __VLS_intrinsics.small)({});
    if (__VLS_ctx.incident.actions?.length) {
        let __VLS_90;
        /** @ts-ignore @type {typeof __VLS_components.elTimeline | typeof __VLS_components.ElTimeline | typeof __VLS_components.elTimeline | typeof __VLS_components.ElTimeline} */
        elTimeline;
        // @ts-ignore
        const __VLS_91 = __VLS_asFunctionalComponent1(__VLS_90, new __VLS_90({}));
        const __VLS_92 = __VLS_91({}, ...__VLS_functionalComponentArgsRest(__VLS_91));
        const { default: __VLS_95 } = __VLS_93.slots;
        for (const [action] of __VLS_vFor((__VLS_ctx.incident.actions))) {
            let __VLS_96;
            /** @ts-ignore @type {typeof __VLS_components.elTimelineItem | typeof __VLS_components.ElTimelineItem | typeof __VLS_components.elTimelineItem | typeof __VLS_components.ElTimelineItem} */
            elTimelineItem;
            // @ts-ignore
            const __VLS_97 = __VLS_asFunctionalComponent1(__VLS_96, new __VLS_96({
                key: (String(action.createdAt)),
                timestamp: (new Date(String(action.createdAt)).toLocaleString()),
            }));
            const __VLS_98 = __VLS_97({
                key: (String(action.createdAt)),
                timestamp: (new Date(String(action.createdAt)).toLocaleString()),
            }, ...__VLS_functionalComponentArgsRest(__VLS_97));
            const { default: __VLS_101 } = __VLS_99.slots;
            __VLS_asFunctionalElement1(__VLS_intrinsics.b, __VLS_intrinsics.b)({});
            (String(action.actionType));
            (String(action.actorUserId));
            __VLS_asFunctionalElement1(__VLS_intrinsics.div, __VLS_intrinsics.div)({
                ...{ class: "muted" },
            });
            /** @type {__VLS_StyleScopedClasses['muted']} */ ;
            (String(action.note || action.result || ''));
            // @ts-ignore
            [incident, incident, evidence,];
            var __VLS_99;
            // @ts-ignore
            [];
        }
        // @ts-ignore
        [];
        var __VLS_93;
    }
    else {
        __VLS_asFunctionalElement1(__VLS_intrinsics.div, __VLS_intrinsics.div)({
            ...{ class: "empty-state" },
        });
        /** @type {__VLS_StyleScopedClasses['empty-state']} */ ;
    }
}
// @ts-ignore
[];
const __VLS_export = (await import('vue')).defineComponent({});
export default {};
