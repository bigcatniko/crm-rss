/**
 * LifeCRM - Client-side JavaScript
 * Minimal JS for progressive enhancement
 */

// HTMX Configuration
// Disable inline indicator styles if you want stricter CSP (remove 'unsafe-inline' from style-src)
// Uncomment to use CSS-only indicators from style.css:
// htmx.config.includeIndicatorStyles = false;

// Close notification handler
document.addEventListener('DOMContentLoaded', function() {
    // Handle notification close buttons
    document.addEventListener('click', function(e) {
        if (e.target.classList.contains('notification-close')) {
            const notification = e.target.closest('.notification');
            if (notification) {
                notification.classList.add('hidden');
            }
        }
    });

    // HTMX error event listener - triggered by HX-Trigger header
    document.body.addEventListener('showError', function(event) {
        const errorNotification = document.getElementById('error-notification');
        const errorMessage = document.getElementById('error-message');

        if (errorNotification && errorMessage) {
            // Extract error details from event
            const detail = event.detail || {};
            const message = detail.message || 'An error occurred';
            const status = detail.status;
            const path = detail.path;
            const timestamp = detail.timestamp;

            // Build error message with status code if available
            let displayMessage = message;
            if (status) {
                displayMessage = '[' + status + '] ' + message;
            }

            // Optionally add path information for debugging (commented out by default)
            // if (path) {
            //     displayMessage += ' (Path: ' + path + ')';
            // }

            errorMessage.textContent = displayMessage;

            // Show the notification
            errorNotification.classList.remove('hidden');

            // Auto-hide after 5 seconds
            setTimeout(function() {
                errorNotification.classList.add('hidden');
            }, 5000);
        }
    });
});
