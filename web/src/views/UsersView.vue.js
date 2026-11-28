import { computed, onMounted, ref } from 'vue';
import { ElMessage } from 'element-plus';
import { Lock } from '@element-plus/icons-vue';
import { api, errorMessage } from '../api/client';
const users = ref([]);
const permissions = ref([]);
const sites = ref([]);
const selectedId = ref('');
const selected = computed(() => users.value.find((item) => item.id === selectedId.value));
const checkedPermissions = ref([]);
const checkedSites = ref([]);
const loading = ref(true);
const saving = ref(false);
const groups = computed(() => {
    const result = new Map();
    for (const permission of permissions.value.filter((item) => !item.rootOnly)) {
        const list = result.get(permission.module) || [];
        list.push(permission);
        result.set(permission.module, list);
    }
    return [...result.entries()];
});
async function load() {
    loading.value = true;
    try {
        const [userData, permissionData, siteData] = await Promise.all([
            api('/api/users'),
            api('/api/permissions'),
            api('/api/sites'),
        ]);
        users.value = userData.users;
        permissions.value = permissionData.permissions;
        sites.value = siteData.sites;
        if (!selectedId.value)
            selectUser(users.value.find((user) => user.isRoot) || users.value[0]);
    }
    catch (error) {
        ElMessage.error(errorMessage(error));
    }
    finally {
        loading.value = false;
    }
}
function selectUser(user) {
    if (!user)
        return;
    selectedId.value = user.id;
    checkedPermissions.value = [...user.permissions];
    checkedSites.value = [...user.siteIds];
}
async function save() {
    const user = selected.value;
    if (!user || user.isRoot)
        return;
    saving.value = true;
    try {
        await api(`/api/users/${user.id}/permissions`, { method: 'put', data: { permissionKeys: checkedPermissions.value } });
        await api(`/api/users/${user.id}/scopes`, { method: 'put', data: { siteIds: checkedSites.value } });
        ElMessage.success('逐用户权限与场所范围已保存');
        await load();
    }
    catch (error) {
        ElMessage.error(errorMessage(error));
    }
    finally {
        saving.value = false;
    }
}
function selectAll(module) {
    const keys = groups.value.find(([name]) => name === module)?.[1].map((item) => item.key) || [];
    if (keys.every((key) => checkedPermissions.value.includes(key))) {
        checkedPermissions.value = checkedPermissions.value.filter((key) => !keys.includes(key));
    }
    else {
        checkedPermissions.value = [...new Set([...checkedPermissions.value, ...keys])];
    }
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
__VLS_asFunctionalElement1(__VLS_intrinsics.section, __VLS_intrinsics.section)({
    ...{ class: "page-intro" },
});
/** @type {__VLS_StyleScopedClasses['page-intro']} */ ;
__VLS_asFunctionalElement1(__VLS_intrinsics.div, __VLS_intrinsics.div)({});
__VLS_asFunctionalElement1(__VLS_intrinsics.div, __VLS_intrinsics.div)({
    ...{ class: "eyebrow" },
});
/** @type {__VLS_StyleScopedClasses['eyebrow']} */ ;
__VLS_asFunctionalElement1(__VLS_intrinsics.h2, __VLS_intrinsics.h2)({});
__VLS_asFunctionalElement1(__VLS_intrinsics.p, __VLS_intrinsics.p)({});
__VLS_asFunctionalElement1(__VLS_intrinsics.div, __VLS_intrinsics.div)({
    ...{ class: "status-pill" },
});
/** @type {__VLS_StyleScopedClasses['status-pill']} */ ;
let __VLS_0;
/** @ts-ignore @type {typeof __VLS_components.elIcon | typeof __VLS_components.ElIcon | typeof __VLS_components.elIcon | typeof __VLS_components.ElIcon} */
elIcon;
// @ts-ignore
const __VLS_1 = __VLS_asFunctionalComponent1(__VLS_0, new __VLS_0({}));
const __VLS_2 = __VLS_1({}, ...__VLS_functionalComponentArgsRest(__VLS_1));
const { default: __VLS_5 } = __VLS_3.slots;
let __VLS_6;
/** @ts-ignore @type {typeof __VLS_components.Lock} */
Lock;
// @ts-ignore
const __VLS_7 = __VLS_asFunctionalComponent1(__VLS_6, new __VLS_6({}));
const __VLS_8 = __VLS_7({}, ...__VLS_functionalComponentArgsRest(__VLS_7));
// @ts-ignore
[vLoading, loading,];
var __VLS_3;
__VLS_asFunctionalElement1(__VLS_intrinsics.section, __VLS_intrinsics.section)({
    ...{ class: "users-layout" },
});
/** @type {__VLS_StyleScopedClasses['users-layout']} */ ;
__VLS_asFunctionalElement1(__VLS_intrinsics.aside, __VLS_intrinsics.aside)({
    ...{ class: "user-list panel" },
});
/** @type {__VLS_StyleScopedClasses['user-list']} */ ;
/** @type {__VLS_StyleScopedClasses['panel']} */ ;
__VLS_asFunctionalElement1(__VLS_intrinsics.div, __VLS_intrinsics.div)({
    ...{ class: "panel-head" },
});
/** @type {__VLS_StyleScopedClasses['panel-head']} */ ;
__VLS_asFunctionalElement1(__VLS_intrinsics.div, __VLS_intrinsics.div)({});
__VLS_asFunctionalElement1(__VLS_intrinsics.span, __VLS_intrinsics.span)({});
__VLS_asFunctionalElement1(__VLS_intrinsics.small, __VLS_intrinsics.small)({});
(__VLS_ctx.users.length);
for (const [user] of __VLS_vFor((__VLS_ctx.users))) {
    __VLS_asFunctionalElement1(__VLS_intrinsics.button, __VLS_intrinsics.button)({
        ...{ onClick: (...[$event]) => {
                __VLS_ctx.selectUser(user);
                // @ts-ignore
                [users, users, selectUser,];
            } },
        key: (user.id),
        ...{ class: "user-row" },
        ...{ class: ({ active: __VLS_ctx.selectedId === user.id }) },
    });
    /** @type {__VLS_StyleScopedClasses['user-row']} */ ;
    /** @type {__VLS_StyleScopedClasses['active']} */ ;
    __VLS_asFunctionalElement1(__VLS_intrinsics.span, __VLS_intrinsics.span)({
        ...{ class: "avatar" },
    });
    /** @type {__VLS_StyleScopedClasses['avatar']} */ ;
    (user.displayName.slice(0, 1));
    __VLS_asFunctionalElement1(__VLS_intrinsics.div, __VLS_intrinsics.div)({});
    __VLS_asFunctionalElement1(__VLS_intrinsics.b, __VLS_intrinsics.b)({});
    (user.displayName);
    __VLS_asFunctionalElement1(__VLS_intrinsics.small, __VLS_intrinsics.small)({});
    (user.username);
    (user.authzVersion);
    if (user.isRoot) {
        let __VLS_11;
        /** @ts-ignore @type {typeof __VLS_components.elTag | typeof __VLS_components.ElTag | typeof __VLS_components.elTag | typeof __VLS_components.ElTag} */
        elTag;
        // @ts-ignore
        const __VLS_12 = __VLS_asFunctionalComponent1(__VLS_11, new __VLS_11({
            size: "small",
            type: "warning",
            effect: "dark",
        }));
        const __VLS_13 = __VLS_12({
            size: "small",
            type: "warning",
            effect: "dark",
        }, ...__VLS_functionalComponentArgsRest(__VLS_12));
        const { default: __VLS_16 } = __VLS_14.slots;
        // @ts-ignore
        [selectedId,];
        var __VLS_14;
    }
    else if (user.permissions.some((key) => __VLS_ctx.permissions.find((p) => p.key === key)?.management)) {
        let __VLS_17;
        /** @ts-ignore @type {typeof __VLS_components.elTag | typeof __VLS_components.ElTag | typeof __VLS_components.elTag | typeof __VLS_components.ElTag} */
        elTag;
        // @ts-ignore
        const __VLS_18 = __VLS_asFunctionalComponent1(__VLS_17, new __VLS_17({
            size: "small",
        }));
        const __VLS_19 = __VLS_18({
            size: "small",
        }, ...__VLS_functionalComponentArgsRest(__VLS_18));
        const { default: __VLS_22 } = __VLS_20.slots;
        // @ts-ignore
        [permissions,];
        var __VLS_20;
    }
    // @ts-ignore
    [];
}
if (__VLS_ctx.selected) {
    __VLS_asFunctionalElement1(__VLS_intrinsics.section, __VLS_intrinsics.section)({
        ...{ class: "permission-workspace panel" },
    });
    /** @type {__VLS_StyleScopedClasses['permission-workspace']} */ ;
    /** @type {__VLS_StyleScopedClasses['panel']} */ ;
    __VLS_asFunctionalElement1(__VLS_intrinsics.div, __VLS_intrinsics.div)({
        ...{ class: "permission-head" },
    });
    /** @type {__VLS_StyleScopedClasses['permission-head']} */ ;
    __VLS_asFunctionalElement1(__VLS_intrinsics.div, __VLS_intrinsics.div)({});
    __VLS_asFunctionalElement1(__VLS_intrinsics.div, __VLS_intrinsics.div)({
        ...{ class: "eyebrow" },
    });
    /** @type {__VLS_StyleScopedClasses['eyebrow']} */ ;
    __VLS_asFunctionalElement1(__VLS_intrinsics.h3, __VLS_intrinsics.h3)({});
    (__VLS_ctx.selected.displayName);
    __VLS_asFunctionalElement1(__VLS_intrinsics.p, __VLS_intrinsics.p)({});
    (__VLS_ctx.selected.isRoot ? 'root 隐式拥有全部权限，不可编辑。' : '默认无权限，按功能模块逐项勾选。');
    if (!__VLS_ctx.selected.isRoot) {
        let __VLS_23;
        /** @ts-ignore @type {typeof __VLS_components.elButton | typeof __VLS_components.ElButton | typeof __VLS_components.elButton | typeof __VLS_components.ElButton} */
        elButton;
        // @ts-ignore
        const __VLS_24 = __VLS_asFunctionalComponent1(__VLS_23, new __VLS_23({
            ...{ 'onClick': {} },
            type: "primary",
            loading: (__VLS_ctx.saving),
        }));
        const __VLS_25 = __VLS_24({
            ...{ 'onClick': {} },
            type: "primary",
            loading: (__VLS_ctx.saving),
        }, ...__VLS_functionalComponentArgsRest(__VLS_24));
        let __VLS_28;
        const __VLS_29 = ({ click: {} },
            { onClick: (__VLS_ctx.save) });
        const { default: __VLS_30 } = __VLS_26.slots;
        // @ts-ignore
        [selected, selected, selected, selected, saving, save,];
        var __VLS_26;
        var __VLS_27;
    }
    if (!__VLS_ctx.selected.isRoot) {
        __VLS_asFunctionalElement1(__VLS_intrinsics.div, __VLS_intrinsics.div)({
            ...{ class: "scope-box" },
        });
        /** @type {__VLS_StyleScopedClasses['scope-box']} */ ;
        __VLS_asFunctionalElement1(__VLS_intrinsics.span, __VLS_intrinsics.span)({});
        let __VLS_31;
        /** @ts-ignore @type {typeof __VLS_components.elCheckboxGroup | typeof __VLS_components.ElCheckboxGroup | typeof __VLS_components.elCheckboxGroup | typeof __VLS_components.ElCheckboxGroup} */
        elCheckboxGroup;
        // @ts-ignore
        const __VLS_32 = __VLS_asFunctionalComponent1(__VLS_31, new __VLS_31({
            modelValue: (__VLS_ctx.checkedSites),
        }));
        const __VLS_33 = __VLS_32({
            modelValue: (__VLS_ctx.checkedSites),
        }, ...__VLS_functionalComponentArgsRest(__VLS_32));
        const { default: __VLS_36 } = __VLS_34.slots;
        for (const [site] of __VLS_vFor((__VLS_ctx.sites))) {
            let __VLS_37;
            /** @ts-ignore @type {typeof __VLS_components.elCheckbox | typeof __VLS_components.ElCheckbox | typeof __VLS_components.elCheckbox | typeof __VLS_components.ElCheckbox} */
            elCheckbox;
            // @ts-ignore
            const __VLS_38 = __VLS_asFunctionalComponent1(__VLS_37, new __VLS_37({
                key: (site.id),
                value: (site.id),
            }));
            const __VLS_39 = __VLS_38({
                key: (site.id),
                value: (site.id),
            }, ...__VLS_functionalComponentArgsRest(__VLS_38));
            const { default: __VLS_42 } = __VLS_40.slots;
            (site.name);
            // @ts-ignore
            [selected, checkedSites, sites,];
            var __VLS_40;
            // @ts-ignore
            [];
        }
        // @ts-ignore
        [];
        var __VLS_34;
    }
    __VLS_asFunctionalElement1(__VLS_intrinsics.div, __VLS_intrinsics.div)({
        ...{ class: "permission-groups" },
    });
    /** @type {__VLS_StyleScopedClasses['permission-groups']} */ ;
    for (const [[module, items]] of __VLS_vFor((__VLS_ctx.groups))) {
        __VLS_asFunctionalElement1(__VLS_intrinsics.article, __VLS_intrinsics.article)({
            key: (module),
            ...{ class: "permission-group" },
        });
        /** @type {__VLS_StyleScopedClasses['permission-group']} */ ;
        __VLS_asFunctionalElement1(__VLS_intrinsics.div, __VLS_intrinsics.div)({
            ...{ class: "permission-group-head" },
        });
        /** @type {__VLS_StyleScopedClasses['permission-group-head']} */ ;
        __VLS_asFunctionalElement1(__VLS_intrinsics.b, __VLS_intrinsics.b)({});
        (module);
        if (!__VLS_ctx.selected.isRoot) {
            let __VLS_43;
            /** @ts-ignore @type {typeof __VLS_components.elButton | typeof __VLS_components.ElButton | typeof __VLS_components.elButton | typeof __VLS_components.ElButton} */
            elButton;
            // @ts-ignore
            const __VLS_44 = __VLS_asFunctionalComponent1(__VLS_43, new __VLS_43({
                ...{ 'onClick': {} },
                text: true,
                size: "small",
            }));
            const __VLS_45 = __VLS_44({
                ...{ 'onClick': {} },
                text: true,
                size: "small",
            }, ...__VLS_functionalComponentArgsRest(__VLS_44));
            let __VLS_48;
            const __VLS_49 = ({ click: {} },
                { onClick: (...[$event]) => {
                        if (!(__VLS_ctx.selected))
                            return;
                        if (!(!__VLS_ctx.selected.isRoot))
                            return;
                        __VLS_ctx.selectAll(module);
                        // @ts-ignore
                        [selected, groups, selectAll,];
                    } });
            const { default: __VLS_50 } = __VLS_46.slots;
            // @ts-ignore
            [];
            var __VLS_46;
            var __VLS_47;
        }
        let __VLS_51;
        /** @ts-ignore @type {typeof __VLS_components.elCheckboxGroup | typeof __VLS_components.ElCheckboxGroup | typeof __VLS_components.elCheckboxGroup | typeof __VLS_components.ElCheckboxGroup} */
        elCheckboxGroup;
        // @ts-ignore
        const __VLS_52 = __VLS_asFunctionalComponent1(__VLS_51, new __VLS_51({
            modelValue: (__VLS_ctx.checkedPermissions),
            disabled: (__VLS_ctx.selected.isRoot),
        }));
        const __VLS_53 = __VLS_52({
            modelValue: (__VLS_ctx.checkedPermissions),
            disabled: (__VLS_ctx.selected.isRoot),
        }, ...__VLS_functionalComponentArgsRest(__VLS_52));
        const { default: __VLS_56 } = __VLS_54.slots;
        for (const [permission] of __VLS_vFor((items))) {
            let __VLS_57;
            /** @ts-ignore @type {typeof __VLS_components.elCheckbox | typeof __VLS_components.ElCheckbox | typeof __VLS_components.elCheckbox | typeof __VLS_components.ElCheckbox} */
            elCheckbox;
            // @ts-ignore
            const __VLS_58 = __VLS_asFunctionalComponent1(__VLS_57, new __VLS_57({
                key: (permission.key),
                value: (permission.key),
            }));
            const __VLS_59 = __VLS_58({
                key: (permission.key),
                value: (permission.key),
            }, ...__VLS_functionalComponentArgsRest(__VLS_58));
            const { default: __VLS_62 } = __VLS_60.slots;
            __VLS_asFunctionalElement1(__VLS_intrinsics.span, __VLS_intrinsics.span)({
                ...{ class: "permission-name" },
            });
            /** @type {__VLS_StyleScopedClasses['permission-name']} */ ;
            (permission.name);
            __VLS_asFunctionalElement1(__VLS_intrinsics.small, __VLS_intrinsics.small)({});
            (permission.key);
            // @ts-ignore
            [selected, checkedPermissions,];
            var __VLS_60;
            // @ts-ignore
            [];
        }
        // @ts-ignore
        [];
        var __VLS_54;
        // @ts-ignore
        [];
    }
}
// @ts-ignore
[];
const __VLS_export = (await import('vue')).defineComponent({});
export default {};
