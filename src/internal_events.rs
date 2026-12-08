use tracing::error;

#[derive(Debug)]
pub struct BufferReadError {
    pub error_code: &'static str,
    pub error: String,
}

impl BufferReadError {
    pub fn emit(self) {
        error!(
            message = "Error encountered during buffer read.",
            error = %self.error,
            error_code = self.error_code,
        );
    }
}
