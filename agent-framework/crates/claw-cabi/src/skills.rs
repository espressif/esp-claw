//! C callers share the Agent's registry; this layer owns no catalog or package state.
use crate::abi::{
    EspErr, ESP_ERR_INVALID_ARG, ESP_ERR_INVALID_SIZE, ESP_ERR_INVALID_STATE, ESP_ERR_NOT_FOUND,
    ESP_ERR_TIMEOUT, ESP_FAIL, ESP_OK,
};
use claw_skill::{is_valid_skill_id, SkillError, SkillId};
use core::ffi::{c_char, CStr};
#[cfg(not(target_os = "espidf"))]
use std::panic::{catch_unwind, AssertUnwindSafe};

fn map_error(error: SkillError) -> EspErr {
    match error {
        SkillError::NotFound(_) => ESP_ERR_NOT_FOUND,
        SkillError::Readonly(_) => ESP_ERR_INVALID_STATE,
        SkillError::Busy => ESP_ERR_TIMEOUT,
        SkillError::TooLarge => ESP_ERR_INVALID_SIZE,
        SkillError::InvalidId(_)
        | SkillError::InvalidUtf8(_)
        | SkillError::MissingOpeningFence(_)
        | SkillError::MissingClosingFence(_)
        | SkillError::InvalidJson(_, _)
        | SkillError::InvalidFrontmatter(_, _) => ESP_ERR_INVALID_ARG,
        _ => ESP_FAIL,
    }
}
#[cfg(not(target_os = "espidf"))]
fn ffi(op: impl FnOnce() -> Result<(), EspErr>) -> EspErr {
    match catch_unwind(AssertUnwindSafe(op)) {
        Ok(Ok(())) => ESP_OK,
        Ok(Err(e)) => e,
        Err(_) => ESP_FAIL,
    }
}

#[cfg(target_os = "espidf")]
fn ffi(op: impl FnOnce() -> Result<(), EspErr>) -> EspErr {
    match op() {
        Ok(()) => ESP_OK,
        Err(e) => e,
    }
}
unsafe fn id(value: *const c_char) -> Result<SkillId, EspErr> {
    if value.is_null() {
        return Err(ESP_ERR_INVALID_ARG);
    }
    let text = unsafe { CStr::from_ptr(value) }
        .to_str()
        .map_err(|_| ESP_ERR_INVALID_ARG)?;
    if !is_valid_skill_id(text) {
        return Err(ESP_ERR_INVALID_ARG);
    }
    Ok(SkillId::new(text))
}
unsafe fn output(buffer: *mut c_char, size: usize, text: &str) -> Result<(), EspErr> {
    if buffer.is_null() || size == 0 {
        return Err(ESP_ERR_INVALID_ARG);
    }
    unsafe {
        *buffer = 0;
    }
    if text.len() >= size || text.as_bytes().contains(&0) {
        return Err(ESP_ERR_INVALID_SIZE);
    }
    unsafe {
        core::ptr::copy_nonoverlapping(text.as_ptr(), buffer.cast(), text.len());
        *buffer.add(text.len()) = 0;
    }
    Ok(())
}

#[no_mangle]
/// # Safety
/// `value` is null or a valid NUL-terminated string for the duration of this call.
pub unsafe extern "C" fn claw_agent_skill_id_is_valid(value: *const c_char) -> bool {
    unsafe { id(value).is_ok() }
}
#[no_mangle]
pub extern "C" fn claw_agent_skills_reload() -> EspErr {
    ffi(|| {
        crate::runtime::skill_registry()?
            .reload()
            .map_err(map_error)
    })
}
#[no_mangle]
/// # Safety
/// `buffer` is writable for `size` bytes. No pointer is retained.
pub unsafe extern "C" fn claw_agent_skills_catalog(buffer: *mut c_char, size: usize) -> EspErr {
    ffi(|| {
        let registry = crate::runtime::skill_registry()?;
        let text = crate::skill_output::catalog(registry.as_ref()).map_err(map_error)?;
        unsafe { output(buffer, size, &text) }
    })
}
#[no_mangle]
/// # Safety
/// `buffer` is writable for `size` bytes. No pointer is retained.
pub unsafe extern "C" fn claw_agent_skills_list(buffer: *mut c_char, size: usize) -> EspErr {
    ffi(|| {
        let text =
            crate::skill_output::list(crate::runtime::skill_registry()?).map_err(map_error)?;
        unsafe { output(buffer, size, &text) }
    })
}
#[no_mangle]
/// # Safety
/// `value` is a valid NUL-terminated string; `buffer` is writable for `size` bytes.
pub unsafe extern "C" fn claw_agent_skill_document(
    value: *const c_char,
    buffer: *mut c_char,
    size: usize,
) -> EspErr {
    ffi(|| {
        let id = unsafe { id(value)? };
        let mut text = String::new();
        crate::runtime::skill_registry()?
            .load_document_into(&id, &mut text)
            .map_err(map_error)?;
        unsafe { output(buffer, size, &text) }
    })
}
#[no_mangle]
/// # Safety
/// `value` is a valid NUL-terminated string. No pointer is retained.
pub unsafe extern "C" fn claw_agent_skill_publish(value: *const c_char) -> EspErr {
    ffi(|| {
        crate::runtime::skill_registry()?
            .publish(&unsafe { id(value)? })
            .map_err(map_error)
    })
}
#[no_mangle]
/// # Safety
/// `value` is a valid NUL-terminated string. No pointer is retained.
pub unsafe extern "C" fn claw_agent_skill_remove(value: *const c_char) -> EspErr {
    ffi(|| {
        crate::runtime::skill_registry()?
            .remove(&unsafe { id(value)? })
            .map_err(map_error)
    })
}
