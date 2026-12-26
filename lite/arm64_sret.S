// Translate Wrapper's explicit output argument to the AAPCS64 indirect-result
// register. Each remaining argument is a pointer or an integer. The original
// SDK call receives its arguments by tail branch, preserving the caller's LR.
.text
.macro sret symbol, argc
    .pushsection .text.\symbol\()_wrapper_arm64_sret, "ax", %progbits
    .p2align 2
    .global \symbol\()_wrapper_arm64_sret
    .hidden \symbol\()_wrapper_arm64_sret
    .type \symbol\()_wrapper_arm64_sret, %function
\symbol\()_wrapper_arm64_sret:
    mov x8, x0
    .if \argc >= 1
        mov x0, x1
    .endif
    .if \argc >= 2
        mov x1, x2
    .endif
    .if \argc >= 3
        mov x2, x3
    .endif
    .if \argc >= 4
        mov x3, x4
    .endif
    .if \argc >= 5
        mov x4, x5
    .endif
    .if \argc >= 6
        mov x5, x6
    .endif
    .if \argc >= 7
        mov x6, x7
    .endif
    // The eighth SDK argument is the ninth argument at the wrapper boundary.
    .if \argc >= 8
        ldr x7, [sp]
    .endif
    // getPersistentKey also has a ninth SDK argument. Shift it down by one
    // slot in the caller's outgoing argument area before the tail call.
    .if \argc == 9
        ldr x9, [sp, #8]
        str x9, [sp]
    .endif
    b \symbol
    .size \symbol\()_wrapper_arm64_sret, . - \symbol\()_wrapper_arm64_sret
    .popsection
.endm

sret _ZN20androidstoreservices30SVSubscriptionStatusMgrFactory6createEv, 0
sret _ZN20androidstoreservices27SVSubscriptionStatusMgrImpl33checkSubscriptionStatusFromSourceERKNSt6__ndk110shared_ptrIN17storeservicescore14RequestContextEEERKNS_23SVSubscriptionStatusMgr26SVSubscriptionStatusSourceE, 3
sret _ZNSt6__ndk110shared_ptrIN17storeservicescore14RequestContextEE11make_sharedIJRNS_12basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEEEEES3_DpOT_, 1
sret _ZNSt6__ndk110shared_ptrIN20androidstoreservices28AndroidPresentationInterfaceEE11make_sharedIJEEES3_DpOT_, 0
sret _ZNSt6__ndk110shared_ptrIN17storeservicescore16AuthenticateFlowEE11make_sharedIJRNS0_INS1_14RequestContextEEEEEES3_DpOT_, 1
sret _ZNK17storeservicescore14RequestContext9userAgentEv, 1
sret _ZNK17storeservicescore18CredentialsRequest6dialogEv, 1
sret _ZN17storeservicescore22ProtocolDialogResponse17valueForTextFieldERKNSt6__ndk110shared_ptrINS_17ProtocolTextFieldEEE, 2
sret _ZN17storeservicescore10DeviceGUID8instanceEv, 0
sret _ZN17storeservicescore10DeviceGUID9configureERKNSt6__ndk112basic_stringIcNS1_11char_traitsIcEENS1_9allocatorIcEEEES9_RKjRKb, 5
sret _ZN17storeservicescore14RequestContext4initERKNSt6__ndk110shared_ptrINS_20RequestContextConfigEEE, 2
sret _ZN21SVFootHillSessionCtrl16getPersistentKeyERKNSt6__ndk112basic_stringIcNS0_11char_traitsIcEENS0_9allocatorIcEEEES8_S8_S8_S8_S8_S8_S8_, 9
sret _ZN21SVFootHillSessionCtrl14decryptContextERKNSt6__ndk112basic_stringIcNS0_11char_traitsIcEENS0_9allocatorIcEEEERKN11SVDecryptor15SVDecryptorTypeERKb, 2
sret _ZN22SVPlaybackLeaseManager12requestAssetERKmRKNSt6__ndk16vectorINS2_12basic_stringIcNS2_11char_traitsIcEENS2_9allocatorIcEEEENS7_IS9_EEEERKb, 4
sret _ZNK17storeservicescore13PlaybackAsset9URLStringEv, 1
sret _ZNK17storeservicescore14RequestContext20storeFrontIdentifierERKNSt6__ndk110shared_ptrINS_6URLBagEEE, 2
sret _ZN17storeservicescore10DeviceGUID4guidEv, 1
sret _ZNK17storeservicescore13PurchaseAsset3URLEv, 1
sret _ZN17storeservicescore14RequestContext8fairPlayEv, 1

.section .note.GNU-stack,"",%progbits
